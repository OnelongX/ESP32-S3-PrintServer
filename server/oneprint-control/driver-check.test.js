import test from 'node:test';
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {mkdtempSync, rmSync, rmdirSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {control,validReport} from './server.js';
import {assess,summarizeCheck,driverSpecs,evidenceKey,identityFor,readReferences,revision} from './driver-check.js';
import {fixedPdf,inspect} from './cups-reference.js';
const id='canon-g3010-ivec', spec=driverSpecs[id];
const refs={[id]:{signature:spec.signature,ppdSha256:'a'.repeat(64),outputSha256:'b'.repeat(64)}};
const sha = x=>createHash('sha256').update(x).digest('hex');
function report(printer={},extra={}) {
  const p={vid:0x04a9,pid:0x183b,mfg:'Canon',mdl:'G3010 series',cmd:'BJRaster3,IVEC',driver:id,...printer};
  p.identity=identityFor(p);
  return {version:'0.3.41-driver-check',uptime:15,heap:70000,rssi:-40,otaValid:true,allowOta:false,allowProfile:false,printer:p,
    print:'completed',scan:'idle',scanner:true,boot:'0'.repeat(32),usbGeneration:2,probe:{hash:spec.hash,bytes:spec.bytes},result:null,
    diagnostics:{capacity:32,overwritten:0,claimed:true,vid:p.vid,pid:p.pid,driver:p.driver,events:[]},...extra};
}
test('identity, selected driver, reference availability and physical verdict are independent',()=>{
  assert.ok(validReport(report()));
  assert.ok(!validReport(report({}, {probe:{...report().probe,bytes:1e9}})));
  assert.equal(assess(report(),refs).driver,'software_verified');
  assert.equal(assess(report()).driver,'fixture_pass');
  assert.equal(assess(report({}, {probe:null}),refs).driver,'selected');
  assert.equal(assess(report({driver:'canon-mg2500'}),refs).driver,'mismatch');
  assert.equal(assess(report({driver:''}),refs).driver,'not_selected');
  assert.equal(assess(report({cmd:'BJRaster3'}),refs).driver,'conflict');
  assert.equal(assess(report({mdl:'G2010'}),refs).model,'conflict');
  assert.equal(assess(report({mdl:'G3810'}),refs).model,'family');
  assert.equal(assess(report({}, {probe:{hash:'f'.repeat(64),bytes:spec.bytes}}),refs).driver,'probe_mismatch');
  assert.equal(assess(report(),refs).physical,'unverified');
  const proof={device:'lab',key:evidenceKey('lab',report()),verdict:'passed'};
  assert.equal(assess(report(),refs,proof).physical,'passed');
  for(const extra of [{usbGeneration:3},{boot:'1'.repeat(32)},{version:'0.3.41'}])
    assert.equal(assess(report({},extra),refs,proof).physical,'unverified');
  assert.equal(assess(report(),refs,{...proof,device:'another'}).physical,'unverified');
});
test('adaptation summary distinguishes confidence, current evidence and missing references',()=>{
  const summary=(r,reference=refs,opts={},physical=null)=>summarizeCheck(r,assess(r,reference,physical),{online:true,cupsEnabled:true,...opts});
  assert.equal(summary(null).level,'no_report');
  assert.equal(summary(report(),refs,{revoked:true,online:false}).level,'revoked');
  assert.equal(summary(report(),refs,{online:false}).level,'stale');
  assert.equal(summary({...report(),diagnostics:{claimed:false}}).level,'disconnected');
  assert.equal(summary({...report(),diagnostics:{...report().diagnostics,driver:'wrong'}}).level,'conflict');
  for(const p of [{mdl:'G2010'},{driver:'wrong'},{cmd:'PCL'}])assert.equal(summary(report(p)).level,'conflict');
  assert.equal(summary(report({}, {probe:{hash:'0'.repeat(64),bytes:1}})).level,'conflict');
  assert.equal(summary(report({cmd:''})).level,'protocol_unknown');
  assert.equal(summary(report({driver:''})).level,'unmatched');
  assert.equal(summary(report({vid:1,pid:2})).level,'unreviewed');
  assert.equal(summary(report({}, {probe:null})).level,'selected');
  assert.equal(summary(report(),{}).level,'fixture_verified');
  assert.equal(summary(report()).level,'software_verified');
  const proof={device:'lab',key:evidenceKey('lab',report()),verdict:'passed'};
  assert.equal(summary(report(),refs,{verifiedAt:123},proof).verifiedAt,123);
  assert.equal(summary(report(),refs,{verifiedAt:123},proof).level,'paper_verified');
  assert.equal(summary(report(),refs,{verifiedAt:123,online:false},proof).verifiedAt,null);
  assert.equal(summary(report(),refs,{}, {...proof,verdict:'failed'}).level,'paper_failed');
  assert.equal(summary(report({}, {usbGeneration:3}),refs,{verifiedAt:123},proof).verifiedAt,null);
});

test('admin confirms only current, software-checked, enrolled USB connection',async()=>{
  const a='e'.repeat(64),d='f'.repeat(64);
  let now=1960000000000;
  const srv=control({allowLegacyAdmin:true,dbPath:':memory:',adminHash:sha(a),references:()=>refs,now:()=>now});
  await new Promise(r=>srv.listen(0,'127.0.0.1',r));
  const url=`http://localhost:${srv.address().port}/api/v1/control/`;
  const req=(p,auth,data)=>fetch(url+p,{headers:{authorization:`Bearer ${auth}`,...(data?{'content-type':'application/json'}:{})},
    method:data?'POST':'GET',body:data?JSON.stringify(data):undefined});
  const action=b=>req('admin/action',a,{id:'lab',...b});
  const poll=async (r,token=d)=>{now+=30000;return (await req('poll',token,r)).status;};
  const state=async (id='lab')=> (await (await req('admin/devices',a)).json()).devices.find(d=>d.id===id);
  try {
    assert.equal((await action({action:'enroll',enrollment:sha(d)})).status,200);
    assert.equal(await poll(report()),200);
    const {proof}=await state();
    const confirm={action:'confirm_print',proof,verdict:'passed'};
    assert.equal((await req('admin/action',d,{...confirm,id:'lab'})).status,403);
    assert.equal((await action(confirm)).status,200);
    assert.equal((await state()).driverCheck.physical,'passed');
    assert.equal((await state()).adaptation.level,'paper_verified');
    assert.equal((await state()).adaptation.verifiedAt,now);
    const other='c'.repeat(64);
    assert.equal((await action({id:'another',action:'enroll',enrollment:sha(other)})).status,200);
    assert.equal(await poll(report(),other),200);
    assert.notEqual((await state('another')).proof,proof);
    assert.equal((await action({id:'another',...confirm})).status,409);
    assert.equal(await poll(report({}, {usbGeneration:3})),200);
    assert.equal((await state()).driverCheck.physical,'unverified');
    assert.equal((await state()).adaptation.verifiedAt,null);
    assert.equal((await action(confirm)).status,409);
    assert.equal((await action({...confirm,proof:(await state()).proof,verdict:'failed'})).status,200);
    const current=await state();
    assert.equal(current.driverCheck.physical,'failed');
    now+=90000;
    assert.equal((await state()).proof,null);
    assert.equal((await state()).adaptation.level,'stale');
    assert.equal((await state()).adaptation.verifiedAt,null);
    assert.equal((await state()).driverCheck.physical,'unverified');
    assert.equal((await action({...confirm,proof:current.proof})).status,409);
    const r=report({}, {usbGeneration:4});
    r.diagnostics.claimed=false;
    assert.equal(await poll(r),200);
    assert.equal((await state()).proof,null);
    assert.equal((await action({...confirm,proof:current.proof})).status,409);
    assert.equal(await poll(report({}, {usbGeneration:5,probe:{...r.probe,bytes:1}})),200);
    assert.equal((await state()).proof,null);
    assert.equal((await action({action:'revoke'})).status,200);
    assert.equal((await state()).proof,null);
  } finally {await new Promise(r=>srv.close(r));}
});
test('CUPS reference reader accepts only bounded reviewed entries',()=>{
  const dir=mkdtempSync(join(tmpdir(),'oneprint-reference-'));
  const path=join(dir,'refs.json');
  const json=JSON.stringify({revision,drivers:refs});
  try {
    for(const invalid of [undefined,dir,path]) assert.deepEqual(readReferences(invalid),{});
    for(const invalid of ['', '{.', 'null', JSON.stringify({revision,drivers:[]}),
      JSON.stringify({revision:'old',drivers:refs}),json.padEnd(8193),
      JSON.stringify({revision,drivers:{[id]:{...refs[id],ppdSha256:'invalid'}}})]){
      writeFileSync(path,invalid);
      assert.deepEqual(readReferences(path),{});
    }
    writeFileSync(path,json.padEnd(8192));
    assert.deepEqual(readReferences(path),refs);
    writeFileSync(path,JSON.stringify({revision,drivers:{...refs,unknown:refs[id]}}));
    assert.deepEqual(readReferences(path),refs);
  } finally {rmSync(path,{force:true});rmdirSync(dir);}
});

test('reference inputs deterministic and malformed outputs rejected',()=>{
  for(const key of Object.keys(driverSpecs)) {
    const p=fixedPdf(key);
    assert.equal(p,fixedPdf(key));
    assert.match(p,/^%PDF-1.4/);
    assert.throws(()=>inspect(key,Buffer.from(p)));
  }
});

test('native fixed fixtures have reviewed fingerprints and valid output', {skip:!process.env.ONEPRINT_PROBE_DIR},async()=>{
  const {readFile}=await import('node:fs/promises');
  const {join}=await import('node:path');
  for(const [key,p] of Object.entries(driverSpecs)) {
    const data=await readFile(join(process.env.ONEPRINT_PROBE_DIR,`${key}.prn`));
    assert.equal(sha(data),p.hash);
    assert.equal(data.length,p.bytes);
    assert.equal(inspect(key,data),p.signature);
    assert.throws(()=>inspect(key,data.subarray(0,data.length-40)));
  }
});
