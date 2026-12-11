import test from 'node:test';
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {DatabaseSync} from 'node:sqlite';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {mkdtemp,rm} from 'node:fs/promises';
import {control} from './server.js';

const hash=s=>createHash('sha256').update(s).digest('hex');
const origin='https://oneprint.cloud';
const first='a'.repeat(64), next='A new secret for this test!', last='Another different password';
const login=(password,username='admin')=>({username,password});
const cookieOf=res=>res.headers.get('set-cookie')?.split(';')[0];
async function start(options={}){
  const app=control({dbPath:':memory:',adminHash:hash(first),...options});
  await new Promise(r=>app.listen(0,'127.0.0.1',r));
  const base=`http://127.0.0.1:${app.address().port}/api/v1/control/`;
  const call=(path,{body,cookie,token,from=origin,site,...extra}={})=>fetch(base+path,{
    method:body?'POST':'GET',body:body?JSON.stringify(body):undefined,
    headers:{...(body?{'Content-Type':'application/json',...(from?{Origin:from}:{})}:{}),...(cookie?{Cookie:cookie}:{}),...(token?{Authorization:`Bearer ${token}`} :{}),...(site?{'Sec-Fetch-Site':site}:{}),...extra}
  });
  return {call,close:()=>new Promise(r=>{app.close(r);app.closeAllConnections();})};
}

test('upgrade from bootstrap to password, CSRF, logout, all-session invalidation and persistence',async()=>{
  const dir=await mkdtemp(join(tmpdir(),'oneprint-admin-'));
  const dbPath=join(dir,'control.sqlite');
  let instance=await start({dbPath});
  const call=(...args)=>instance.call(...args);
  const log=(password,opts={})=>call('admin/login',{body:login(password),...opts});
  const change=(cookie,currentPassword,newPassword,opts={})=>call('admin/password',{cookie,body:{currentPassword,newPassword},...opts});
  try{
    assert.equal((await call('admin/devices')).status,401);
    assert.equal((await call('admin/devices',{token:first})).status,403);
    assert.equal((await log(first,{from:null})).status,403);
    assert.equal((await log(first,{from:'https://example.test'})).status,403);
    const boot=await log(first);
    assert.equal(boot.status,200);
    assert.deepEqual(await boot.json(),{username:'admin',mustChange:true});
    assert.match(boot.headers.get('set-cookie'),/^__Host-oneprint_admin=[a-f0-9]{64}; Path=\/; Max-Age=28800; Secure; HttpOnly; SameSite=Strict$/);
    assert.match(boot.headers.get('cache-control'),/^no-store/);
    const cookie=cookieOf(boot);
    assert.equal((await call('admin/devices',{cookie})).status,403);
    assert.equal((await change(cookie,first,next,{site:'cross-site'})).status,403);
    assert.equal((await change(cookie,first,'short')).status,400);
    assert.equal((await change(cookie,'incorrect-current',next)).status,401);
    assert.equal((await change(cookie,first,next)).status,200);
    assert.equal((await call('admin/session',{cookie})).status,401);
    assert.equal((await log(first)).status,401);
    const account=await log(next);
    assert.deepEqual(await account.json(),{username:'admin',mustChange:false});
    const a=cookieOf(account), b=cookieOf(await log(next));
    assert.notEqual(a,b);
    assert.equal((await call('poll',{cookie:a,body:{}})).status,401);
    assert.equal((await call('cups',{cookie:a})).status,401);
    assert.equal((await call('admin/devices',{cookie:`${a}; ${b}`})).status,401);
    const enroll={action:'enroll',id:'desk',enrollment:hash('b'.repeat(64))};
    assert.equal((await call('admin/action',{cookie:a,body:enroll,from:'https://example.test'})).status,403);
    assert.equal((await call('admin/action',{cookie:a,body:enroll})).status,200);
    assert.equal((await call('admin/devices',{token:'b'.repeat(64)})).status,403);
    assert.equal((await change(a,next,first)).status,400);
    assert.equal((await change(a,next,last)).status,200);
    for(const c of [a,b])assert.equal((await call('admin/devices',{cookie:c})).status,401);
    const current=cookieOf(await log(last));
    assert.equal((await call('admin/logout',{cookie:current,body:{},from:null})).status,403);
    assert.equal((await call('admin/session',{cookie:current})).status,200);
    const logout=await call('admin/logout',{cookie:current,body:{}});
    assert.match(logout.headers.get('set-cookie'),/Max-Age=0/);
    assert.equal((await call('admin/session',{cookie:current})).status,401);
    await instance.close();
    const db=new DatabaseSync(dbPath,{readOnly:true});
    try{
      const row=db.prepare('SELECT salt,secret FROM admin_account').get();
      assert.match(row.salt,/^[a-f0-9]{48}$/);assert.match(row.secret,/^[a-f0-9]{64}$/);assert.notEqual(row.secret,hash(last));
    }finally{db.close();}
    instance=await start({dbPath,adminHash:undefined});
    assert.equal((await log(next)).status,401);
    const c=cookieOf(await log(last));
    const view=await(await call('admin/devices',{cookie:c})).json();
    assert.equal(view.devices[0].id,'desk');
    assert.ok(view.audit.some(a=>a.action==='admin_password_changed'));
    assert.ok(!JSON.stringify(view).includes(last));
  }finally{await instance.close();await rm(dir,{force:true,recursive:true});}
});

test('login backoff and idle/absolute session expiry',async()=>{
  let now=1800000000000;
  const {call,close}=await start({now:()=>now});
  const log=(password,username)=>call('admin/login',{body:login(password,username)});
  try{
    for(let i=0;i<5;i++)assert.equal((await log(first,'not-admin')).status,401);
    const limited=await log(first);
    assert.equal(limited.status,429);assert.equal(limited.headers.get('retry-after'),'30');
    now+=30000;
    let cookie=cookieOf(await log(first));
    now+=30*60*1000;
    assert.equal((await call('admin/session',{cookie})).status,401);
    cookie=cookieOf(await log(first));
    for(let i=0;i<47;i++){
      now+=10*60*1000;assert.equal((await call('admin/session',{cookie})).status,200);
    }
    now+=10*60*1000;assert.equal((await call('admin/session',{cookie})).status,401);
  }finally{await close();}
});
