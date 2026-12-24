import { isIPv4 } from 'node:net';
import { createServer } from 'node:http';
import { DatabaseSync } from 'node:sqlite';
import { createHash, randomUUID } from 'node:crypto';
import { closeSync, existsSync, mkdirSync, openSync, readdirSync, readFileSync, readSync, statSync, unlinkSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { checkOta, trustAnchor, newer } from '../oneprint-api/publish.js';
import { boundedRead, OTA_MAX } from '../oneprint-api/server.js';
import { assess, summarizeCheck, canRecordPrint, evidenceKey, readReferences, validHash, identityFor } from './driver-check.js';
import {cupsRoute, readPdf, workerClient, looksLikePrint, digestBytes, CupsFailure, conversionFailure} from './cups-job.js';
import {adminAuth} from './admin-auth.js';
import {diagnose} from './diagnose.js';
const hex = /^[a-f0-9]{64}$/;
const version = /^\d{1,5}\.\d{1,5}\.\d{1,5}(?:-[A-Za-z0-9.-]+)?$/;
const name = /^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$/;
const taskId = /^[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}$/;
const hash = s => createHash('sha256').update(s).digest('hex');
const autoId = digest => 'op-' + hash('OnePrint registration v1:' + digest).slice(0,24);
const PENDING_MAX=100, PENDING_TTL=15*60*1000, PENDING_FRESH=90000;
// Anonymous registration is unconditional, so the service needs its own ceiling
// and a global rate window: a single host must not fill the SQLite file.
const DEVICE_MAX=Number(process.env.ONEPRINT_MAX_DEVICES||2000);
const REGISTRATIONS_PER_MIN=Number(process.env.ONEPRINT_MAX_REGISTRATIONS_PER_MIN||30);
const keys = (o, expected) => o && typeof o === 'object' && !Array.isArray(o) && Object.keys(o).every(k=>expected.includes(k));
const str = (s,n) => typeof s === 'string' && s.length <= n && /^[\x20-\x7e]*$/.test(s);
const num = n => Number.isSafeInteger(n) && n>=0 && n<=0xffffffff;
const signed = n => Number.isSafeInteger(n) && n>=-2147483648 && n<=0xffffffff;
const states = ['idle','pending','held','processing','completed','canceled','aborted','waiting','scanning','done','failed',''];
const kinds = ['host','attach','ids','open_failed','no_print','setup_failed','print_if','scan_if','no_scan','scan_claim_failed','driver','detach','transfer','timeout','reconnect','scan_failed','ignored','brother_reject','brother_wait','raw_result','scan_driver'];
function validSnapshot(r){
  const bit=v=>v===0||v===1;
  const slot=v=>num(v)&&v>=1&&v<=4;
  return keys(r,['id','schema','version','uptime','usbip','ipp','scanner','printing','scanning','ports','jobs','scans']) &&
    typeof r.version==='string' && /^lite-[0-9.]{1,24}$/.test(r.version) && num(r.uptime) &&
    [r.usbip,r.ipp,r.scanner,r.printing,r.scanning].every(bit) &&
    Array.isArray(r.ports)&&r.ports.length===4&&r.ports.every((p,i)=>
      keys(p,['usb','raw','listening','owner','waiting'])&&p.usb===i+1&&p.raw===(i?9110+i:9100)&&bit(p.listening)&&num(p.owner)&&p.owner<=3&&num(p.waiting)) &&
    Array.isArray(r.jobs)&&r.jobs.length<=12&&r.jobs.every(j=>
      (keys(j,['s','usb','source','result','bytes']) ||
       (keys(j,['s','usb','source','result','bytes','seq','path','rx','waitMs','response']) &&
        num(j.seq)&&num(j.path)&&j.path<=2&&num(j.response)&&j.response<=4&&num(j.rx)&&num(j.waitMs)))&&slot(j.usb)&&num(j.s)&&num(j.bytes)&&num(j.result)&&j.result<=(j.source==='RAW'?13:12)&&['RAW','IPP'].includes(j.source)) &&
    Array.isArray(r.scans)&&r.scans.length<=6&&r.scans.every(t=>
      keys(t,['s','usb','reason','waitMs','workMs','exit'])&&slot(t.usb)&&num(t.s)&&signed(t.exit)&&num(t.waitMs)&&num(t.workMs)&&
      ['selection','offline','changed','storage','ok','cancelled','deadline','output','device_timeout','device','empty','rebind','usb','read_end','scanimage'].includes(t.reason));
}
function validFirmware(f,p) {
  if(f==null)return true;
  return p.vid===0x03f0 && [0x4117,0x2b17].includes(p.pid) &&
    keys(f,['stage','path','bytes','needs','error']) && num(f.bytes) && typeof f.needs==='boolean' &&
    ['none','fresh','cached','descriptor'].includes(f.path) &&
    ['idle','queued','uploading','checking','ready','compat_ready','sent_unconfirmed','failed'].includes(f.stage) &&
    ['none','timeout','memory','conflict','identity','interrupted','unconfirmed','other'].includes(f.error) &&
    (f.stage!=='compat_ready'||(!f.needs && f.path!=='none' && f.bytes===(p.pid===0x2b17?128999:129143)));
}
export function validReport(r) {
  return keys(r,['version','uptime','heap','rssi','otaValid','allowOta','allowProfile','printer','firmware','print','scan','diagnostics','cupsFallback','result','scanner','boot','usbGeneration','probe','catalog']) && (r.usbGeneration===undefined || num(r.usbGeneration)) && (r.catalog===undefined || num(r.catalog)) &&
    (r.cupsFallback===undefined||typeof r.cupsFallback==='boolean') && (r.scanner===undefined || typeof r.scanner==='boolean') && (r.boot===undefined || typeof r.boot==='string' && /^[a-f0-9]{32}$/.test(r.boot)) &&
    (r.probe==null || keys(r.probe,['bytes','hash']) && num(r.probe.bytes) && r.probe.bytes>0 && r.probe.bytes<=2*1024*1024 && validHash(r.probe.hash)) && typeof r.version==='string' && version.test(r.version) && r.version.length<32 && r.version.split('-')[0].split('.').every(n=>Number(n)<=65535) && num(r.uptime) && num(r.heap) && signed(r.rssi) && ['otaValid','allowOta','allowProfile'].every(k=>typeof r[k]==='boolean') &&
    keys(r.printer,['vid','pid','mfg','mdl','cmd','driver','identity']) && ['vid','pid'].every(k=>num(r.printer[k])&&r.printer[k]<=65535) && ['mfg','mdl','cmd'].every(k=>str(r.printer[k],95)) && str(r.printer.driver,47) && typeof r.printer.identity==='string' && hex.test(r.printer.identity) &&
    validFirmware(r.firmware,r.printer) &&
    states.includes(r.print) && states.includes(r.scan) &&
    keys(r.diagnostics,['capacity','overwritten','claimed','vid','pid','driver','events']) && num(r.diagnostics.capacity) && num(r.diagnostics.overwritten) && typeof r.diagnostics.claimed==='boolean' && num(r.diagnostics.vid) && num(r.diagnostics.pid) && str(r.diagnostics.driver,47) && Array.isArray(r.diagnostics.events) && r.diagnostics.events.length<=32 && r.diagnostics.events.every(e=>keys(e,['s','kind','a','b','label','row','header','declared','missing','planes','zlp','polls','bed_max','bed_mm'])&&num(e.s)&&kinds.includes(e.kind)&&signed(e.a)&&signed(e.b)&&str(e.label,47)&&Object.entries(e).every(([k,v])=>['kind','label'].includes(k)||signed(v))) &&
    (r.result===null || keys(r.result,['id','state']) && typeof r.result.id==='string' && taskId.test(r.result.id) && ['failed','rebooting','installed','rolled_back','applied','downloaded'].includes(r.result.state));
}
const HP_FIRMWARE_DIRS=(process.env.HP_FIRMWARE_DIRS||'/hp/device-api,/hp/intake').split(',').filter(Boolean);
const walkFirmware=(dir,out,depth)=>{
  if(depth>4)return;
  let entries;
  try{entries=readdirSync(dir,{withFileTypes:true});}catch{return;}
  for(const e of entries){
    const p=join(dir,e.name);
    if(e.isDirectory())walkFirmware(p,out,depth+1);
    else if(e.name.endsWith('.dl'))out.push(p);
  }
};
const hpFirmwareList=()=>{
  const files=[];
  for(const dir of HP_FIRMWARE_DIRS)walkFirmware(dir,files,0);
  return files.map(p=>{const st=statSync(p);return {name:p.split(/[\\\\/]/).pop(),path:p,size:st.size,at:st.mtimeMs,sha256:createHash('sha256').update(readFileSync(p)).digest('hex')};})
    .sort((a,b)=>a.name.localeCompare(b.name));
};
const rawBody=async(req,max)=>{const chunks=[];let len=0;for await(const c of req){len+=c.length;if(len>max)throw Error('too large');chunks.push(c);}return Buffer.concat(chunks);};
async function body(req,max=16384) {
  if(req.headers['content-type']!=='application/json') throw Error('bad type');
  const n=Number(req.headers['content-length']); if(!Number.isInteger(n)||n<1||n>max) throw Error('bad length');
  const chunks=[]; let len=0; for await(const c of req){len+=c.length;if(len>n)throw Error('too large');chunks.push(c);} if(len!==n)throw Error('short body');
  return JSON.parse(Buffer.concat(chunks).toString('utf8'));
}
// OPC1: magic, version, count, body length, entries, then the 64-byte
// ECDSA P-256 signature over the body. The firmware parser rejects anything
// that does not match this byte-for-byte.
export function catalogBlob(version, entries) {
  const head=Buffer.alloc(16);
  head.write('OPC1',0,'ascii');
  head.writeUInt32LE(version,4);
  head.writeUInt32LE(entries.length,8);
  const parts=[];let len=16;
  for(const e of entries){
    const d=Buffer.from(e.driver,'ascii'),m=Buffer.from(e.mfg||'','ascii'),md=Buffer.from(e.mdl||'','ascii'),c=Buffer.from(e.cmd||'','ascii');
    const h=Buffer.alloc(8);
    h.writeUInt16LE(e.vid,0);h.writeUInt16LE(e.pid,2);
    h[4]=d.length;h[5]=m.length;h[6]=md.length;h[7]=c.length;
    parts.push(h,d,m,md,c);len+=8+d.length+m.length+md.length+c.length;
  }
  head.writeUInt32LE(len,12);
  return Buffer.concat([head,...parts]);
}
const CONTROL_VIEWS=new Set(['/control/','/control/overview','/control/devices','/control/updates','/control/drivers','/control/firmware','/control/conversion','/control/history','/control/account']);
const ASSET_HASH=createHash('sha256').update(readFileSync(new URL('app.js',import.meta.url))).update(readFileSync(new URL('style.css',import.meta.url))).digest('hex').slice(0,12);
export function control({dbPath, adminHash, dataDir, adminOrigin='https://oneprint.cloud', allowLegacyAdmin=false, otaKey=()=>trustAnchor('ota'), profileKey=()=>trustAnchor('adapter'), now=()=>Date.now(), validateOta=checkOta, references=()=>readReferences(process.env.CONTROL_CUPS_REFERENCE), convert=workerClient(process.env.CONTROL_CUPS_SOCKET), maxDevices=DEVICE_MAX, registrationsPerMin=REGISTRATIONS_PER_MIN}) {
  const catalogDir=join(dirname(dbPath),'catalog');
  const db=new DatabaseSync(dbPath); db.exec(`PRAGMA journal_mode=WAL; PRAGMA busy_timeout=3000;
    CREATE TABLE IF NOT EXISTS device(id TEXT PRIMARY KEY, token_hash TEXT UNIQUE NOT NULL, revoked INTEGER DEFAULT 0, seen INTEGER DEFAULT 0, report TEXT, identified INTEGER DEFAULT 0);
    CREATE TABLE IF NOT EXISTS device_lan(device TEXT PRIMARY KEY, ip TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS pending_device(id TEXT PRIMARY KEY, token_hash TEXT UNIQUE NOT NULL, created INTEGER NOT NULL, seen INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS task(id TEXT PRIMARY KEY, device TEXT NOT NULL, kind TEXT NOT NULL, payload TEXT NOT NULL, state TEXT NOT NULL, expires INTEGER NOT NULL, created INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS print_evidence(device TEXT PRIMARY KEY, key TEXT NOT NULL, verdict TEXT NOT NULL, at INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS catalog_rule(vid INTEGER NOT NULL, pid INTEGER NOT NULL, driver TEXT NOT NULL, mfg TEXT NOT NULL DEFAULT '', mdl TEXT NOT NULL DEFAULT '', cmd TEXT NOT NULL DEFAULT '', updated INTEGER NOT NULL, PRIMARY KEY(vid,pid));
    CREATE TABLE IF NOT EXISTS cups_job(id TEXT PRIMARY KEY, device TEXT NOT NULL, identity TEXT NOT NULL, driver TEXT NOT NULL, state TEXT NOT NULL, at INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS cups_candidate(identity TEXT PRIMARY KEY, vid INTEGER, pid INTEGER, mfg TEXT, mdl TEXT, cmd TEXT, seen INTEGER, conversions INTEGER DEFAULT 0, physical TEXT DEFAULT 'unverified');
    CREATE TABLE IF NOT EXISTS cups_profile(identity TEXT PRIMARY KEY, wire TEXT NOT NULL, revision INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS audit(at INTEGER, action TEXT, device TEXT, task TEXT);
    CREATE TABLE IF NOT EXISTS cups_job_failure(job TEXT PRIMARY KEY, reason TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS catalog(version INTEGER PRIMARY KEY, sha256 TEXT NOT NULL, size INTEGER NOT NULL, created INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS diagnostic(id TEXT PRIMARY KEY, device TEXT NOT NULL, body TEXT NOT NULL, created INTEGER NOT NULL);
    CREATE INDEX IF NOT EXISTS idx_diagnostic_device_created ON diagnostic(device, created DESC);
    CREATE INDEX IF NOT EXISTS idx_audit_at ON audit(at DESC);
    CREATE TRIGGER IF NOT EXISTS cups_job_remove_failure AFTER DELETE ON cups_job BEGIN
      DELETE FROM cups_job_failure WHERE job=OLD.id;
    END;
    BEGIN IMMEDIATE;
    INSERT OR REPLACE INTO cups_job_failure SELECT id,'server_interrupted' FROM cups_job WHERE state='converting';
    UPDATE cups_job SET state='conversion_failed' WHERE state='converting';
    DELETE FROM cups_job_failure WHERE job NOT IN (SELECT id FROM cups_job);
    COMMIT;`);
  if (!db.prepare('PRAGMA table_info(device)').all().some(c => c.name === 'identified'))
    db.exec('ALTER TABLE device ADD COLUMN identified INTEGER DEFAULT 0');
  db.exec('UPDATE device SET identified=1 WHERE report IS NOT NULL AND identified=0');
  let converting=false;
  const audit=(action,id='',task='')=>{db.prepare('INSERT INTO audit VALUES(?,?,?,?)').run(now(),action,id,task);db.exec('DELETE FROM audit WHERE rowid NOT IN (SELECT rowid FROM audit ORDER BY rowid DESC LIMIT 2000)');};
  // Expiry prevents new delivery, but cannot undo an already issued operation.
  const expire=()=>{
    for(const t of db.prepare("SELECT id,device,state FROM task WHERE state IN ('queued','dispatched','rebooting') AND expires<=?").all(now())) {
      const state=t.state==='queued'?'expired':'unconfirmed';
      db.prepare('UPDATE task SET state=? WHERE id=?').run(state,t.id);
      audit(state,t.device,t.id);
    }
  };
  const transaction=fn=>{
    db.exec('BEGIN IMMEDIATE');
    try {const result=fn();db.exec('COMMIT');return result;}
    catch(e){db.exec('ROLLBACK');throw e;}
  };
  const auth=adminAuth({db,bootstrapHash:adminHash,origin:adminOrigin,now,audit,transaction,allowLegacyAdmin});
  const prunePending=()=>db.prepare('DELETE FROM pending_device WHERE created<=?').run(now()-PENDING_TTL);
  // Unconditional registration: a device that presents its credential is
  // enrolled immediately; there is no administrator approval step.
  // One rolling minute of anonymous registrations, shared by every client.
  let regWindow={start:0,count:0};
  const register=digest=>transaction(()=>{
    const enrolled=db.prepare('SELECT revoked FROM device WHERE token_hash=?').get(digest);
    if(enrolled)return enrolled.revoked?410:200;
    prunePending();
    if(db.prepare('SELECT COUNT(*) AS n FROM device').get().n>=maxDevices)return 503;
    const at=now();
    if(at-regWindow.start>=60000){regWindow.start=at;regWindow.count=0;}
    if(++regWindow.count>registrationsPerMin)return 429;
    const id=autoId(digest);
    if(db.prepare('SELECT 1 FROM device WHERE id=?').get(id))return 409;
    db.prepare('INSERT INTO device(id,token_hash,revoked,seen,report) VALUES(?,?,0,0,NULL)').run(id,digest);
    audit('approve_registration',id,null);
    return 200;
  });
  function acceptPoll(d,r,digest,ip){
    return transaction(()=>{
      const current=db.prepare('SELECT seen FROM device WHERE id=? AND revoked=0 AND token_hash=?').get(d.id,digest);
      if(!current)return {status:404};
      if(current.seen&&now()-current.seen<3000)return {status:429};
      // A report without a real USB printer identity (0000:0000) is noise:
      // keep the device, but drop the report so it never enters the inventory.
      if(isIPv4(ip) && /^(?:10\.|192\.168\.|172\.(?:1[6-9]|2[0-9]|3[01])\.)/.test(ip))
        db.prepare('INSERT OR REPLACE INTO device_lan(device,ip) VALUES(?,?)').run(d.id,ip);
      else db.prepare('DELETE FROM device_lan WHERE device=?').run(d.id);
      const realPrinter=!!(r.printer&&(r.printer.vid||r.printer.pid));
      db.prepare('UPDATE device SET seen=?,report=?,identified=CASE WHEN ? THEN 1 ELSE identified END WHERE id=?').run(now(),realPrinter?JSON.stringify(r):null,realPrinter?1:0,d.id);
      const p=r.printer;
      if(convert&&r.diagnostics.claimed&&!p.driver&&!r.diagnostics.driver&&p.vid&&p.pid&&p.vid===r.diagnostics.vid&&p.pid===r.diagnostics.pid&&p.identity===identityFor(p)) {
        db.prepare('INSERT INTO cups_candidate(identity,vid,pid,mfg,mdl,cmd,seen) VALUES(?,?,?,?,?,?,?) ON CONFLICT(identity) DO UPDATE SET seen=excluded.seen').run(p.identity,p.vid,p.pid,p.mfg,p.mdl,p.cmd,now());
        db.exec('DELETE FROM cups_candidate WHERE identity IN (SELECT identity FROM cups_candidate ORDER BY seen DESC,identity LIMIT -1 OFFSET 1000)');
      }
      expire();
      if(r.result){
        const t=db.prepare('SELECT * FROM task WHERE id=? AND device=?').get(r.result.id,d.id);
        if(t&&['dispatched','rebooting','unconfirmed'].includes(t.state)){
          const p=JSON.parse(t.payload),state=r.result.state;
          const valid=t.kind==='ota'&&(
            (state==='installed'&&r.otaValid&&r.version===p.version)||
            (state==='rolled_back'&&r.otaValid&&r.version!==p.version)||state==='failed'||
            (state==='rebooting'&&t.state==='dispatched'))||
            t.kind==='profile'&&['applied','failed'].includes(state)||
            t.kind==='dl'&&['downloaded','failed'].includes(state);
          if(valid&&state!==t.state){db.prepare('UPDATE task SET state=? WHERE id=?').run(state,t.id);audit(state,d.id,t.id);}
        }
      }
      const t=db.prepare("SELECT * FROM task WHERE device=? AND state IN ('queued','dispatched','rebooting') ORDER BY CASE WHEN kind='diag' THEN 0 ELSE 1 END,created LIMIT 1").get(d.id);
      let command='none';
      if(t&&t.state!=='rebooting'){
        const p=JSON.parse(t.payload);
        if(t.kind==='ota'&&r.allowOta&&r.otaValid&&newer(p.version,r.version))command=`ota ${t.id} ${p.sha256} ${p.size} ${p.version}`;
        if(t.kind==='profile'&&r.allowProfile&&r.printer.identity===p.identity)command=`profile ${t.id} ${p.wire}`;
        if(t.kind==='diag')command=`diag ${t.id}`;
        if(t.kind==='dl'&&r.allowProfile&&typeof p.sha256==='string')command=`dl ${t.id} ${p.sha256}`;
        if(command!=='none'&&t.state==='queued'){db.prepare("UPDATE task SET state='dispatched' WHERE id=?").run(t.id);audit('dispatched',d.id,t.id);}
      }
      // Non-executable, pre-signed, paper-verified model rule; retain the
      // existing maintenance queue, approval switch and receipt semantics.
      if (!t && r.cupsFallback && r.printer.vid===0x04a9 && r.printer.pid===0x183b && r.printer.vid===r.diagnostics.vid && r.printer.pid===r.diagnostics.pid && !r.diagnostics.driver && r.allowProfile && r.diagnostics.claimed && !r.printer.driver && !r.printer.cmd && identityFor(r.printer)===r.printer.identity) {
        const p=db.prepare("SELECT p.wire,p.revision FROM cups_profile p JOIN cups_candidate c USING(identity) WHERE p.identity=? AND p.wire!='' AND c.physical='passed'").get(r.printer.identity);
        if(p&&!db.prepare("SELECT 1 FROM task WHERE device=? AND kind='profile' AND json_extract(payload,'$.wire')=? AND state!='canceled'").get(d.id,p.wire)) {
          const id=randomUUID();
          db.prepare('INSERT INTO task VALUES(?,?,?,?,?,?,?)').run(id,d.id,'profile',JSON.stringify({wire:p.wire,identity:r.printer.identity}),'dispatched',now()+3600000,now());
          audit('cups_local_profile',d.id,id);
          command=`profile ${id} ${p.wire}`;
        }
      }
      // A published catalog older than the device's report goes out once the
      // device confirms the new version, so a lost download retries.
      if(command==='none'&&(r.catalog!==undefined||!r.version.includes('-r6830-'))){
        const c=db.prepare('SELECT version,sha256,size FROM catalog ORDER BY version DESC LIMIT 1').get();
        if(c&&(r.catalog===undefined||r.catalog<c.version))command=`catalog ${c.version} ${c.sha256} ${c.size}`;
      }
      if(command==='none'&&convert&&r.cupsFallback&&r.boot&&r.usbGeneration!==undefined&&cupsRoute(r,references()))command='cups-ready';
      return {status:200,command};
    });
  }
  const reply=(res,status,body,type='application/json')=>{const data=Buffer.from(type==='application/json'?JSON.stringify(body):body);res.writeHead(status,{'Content-Type':type,'Content-Length':data.length,'Cache-Control':'no-store, private','Vary':'Cookie, Authorization','X-Content-Type-Options':'nosniff','Referrer-Policy':'no-referrer','Content-Security-Policy':"default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'"});res.end(data);};
  const server=createServer({requestTimeout:10000,headersTimeout:8000,maxHeaderSize:8192},async(req,res)=>{
    try {
      const url=req.url, method=req.method;
      if(method==='GET'&&(url==='/control/'||url.startsWith('/control/'))) {
        // History-mode admin: assets carry a content hash so a deploy is never
        // masked by a CDN copy of the previous app.js, and every route falls
        // back to index.html.
        const asset=/^\/control\/(app|style)\.([0-9a-f]{12})\.(js|css)$/.exec(url);
        if(asset) {
          if(asset[2]!==ASSET_HASH)return reply(res,404,{});
          const file=asset[1]==='app'?'app.js':'style.css';
          return reply(res,200,readFileSync(new URL(file,import.meta.url)),
            asset[3]==='js'?'text/javascript; charset=utf-8':'text/css; charset=utf-8');
        }
        if(!CONTROL_VIEWS.has(url))return reply(res,404,{});
        const page=readFileSync(new URL('index.html',import.meta.url),'utf8')
          .replace('app.js',`app.${ASSET_HASH}.js`).replace('style.css',`style.${ASSET_HASH}.css`);
        return reply(res,200,page,'text/html; charset=utf-8');
      }
      const art=/^\/catalog\/v1\/printer\/([a-f0-9]{64})\.bin$/.exec(url);
      if(art){
        if(method!=='GET')return reply(res,405,{});
        const row=db.prepare('SELECT size FROM catalog WHERE sha256=?').get(art[1]);
        if(!row)return reply(res,404,{});
        let data;
        try{data=readFileSync(join(catalogDir,art[1]+'.bin'));}catch{return reply(res,404,{});}
        if(data.length!==row.size)return reply(res,500,{});
        return reply(res,200,data,'application/octet-stream');
      }
      if(url==='/api/v1/control/catalog/rules'&&method==='GET') {
        return reply(res,200,{rules:db.prepare('SELECT vid,pid,driver,mfg,mdl,cmd FROM catalog_rule ORDER BY vid,pid').all()});
      }
      if(url==='/api/v1/control/catalog'&&method==='POST') {
        // Key-authorized publishing: only the holder of the adapter private key
        // can produce a valid OPC1 signature, so the offline signer may publish
        // without an admin session. This is the one-command operator path.
        try {
        const data=await body(req,24000);
        const wire=data?.wire;
        if(typeof wire!=='string'||!/^[a-f0-9]+$/.test(wire)||wire.length%2)return reply(res,400,{});
        const blob=Buffer.from(wire,'hex');
        if(blob.length<80||blob.length>20000||blob.subarray(0,4).toString()!=='OPC1')return reply(res,400,{});
        const version=blob.readUInt32LE(4),count=blob.readUInt32LE(8),bodyLength=blob.readUInt32LE(12);
        if(!version||!count||count>128||bodyLength<16||bodyLength+64!==blob.length)return reply(res,400,{});
        let at=16;
        for(let i=0;i<count;i++){
          if(at+8>bodyLength)return reply(res,400,{});
          const il=blob[at+4],ml=blob[at+5],dl=blob[at+6],cl=blob[at+7];
          if(!il||il>40||ml>40||dl>40||cl>40)return reply(res,400,{});
          at+=8+il+ml+dl+cl;
          if(at>bodyLength)return reply(res,400,{});
        }
        if(at!==bodyLength)return reply(res,400,{});
        const {verify}=await import('node:crypto');
        if(!verify('sha256',blob.subarray(0,bodyLength),{key:await profileKey(),dsaEncoding:'ieee-p1363'},blob.subarray(bodyLength)))return reply(res,400,{});
        const sha256=createHash('sha256').update(blob).digest('hex');
        const existing=db.prepare('SELECT sha256 FROM catalog WHERE version=?').get(version);
        if(existing)return existing.sha256===sha256?reply(res,200,{ok:true,idempotent:true,version}):reply(res,409,{error:'version_conflict'});
        const latest=db.prepare('SELECT max(version) AS v FROM catalog').get().v;
        if(latest&&version<latest)return reply(res,409,{error:'version_regression'});
        mkdirSync(catalogDir,{recursive:true});
        writeFileSync(join(catalogDir,sha256+'.bin'),blob);
        db.prepare('INSERT INTO catalog(version,sha256,size,created) VALUES(?,?,?,?)').run(version,sha256,blob.length,now());
        audit('catalog_published','','');
        return reply(res,200,{ok:true,version,sha256,count});
        } catch(e) {
          console.error('catalog publish failed:', e);
          return reply(res,500,{error:'catalog_publish_failed'});
        }
      }
      const token=/^Bearer ([a-f0-9]{64})$/.exec(req.headers.authorization||'')?.[1];
      const digest=token&&req.headersDistinct.authorization?.length===1?hash(token):null;
      const adminPath=url.startsWith('/api/v1/control/admin/');
      if(adminPath&&['login','logout','session','password'].includes(url.slice('/api/v1/control/admin/'.length)))
        return await auth.endpoint(req,res,reply,body);
      const authorized=()=>{
        const decision=auth.authorize(req,digest);
        if(decision.status===200)return true;
        reply(res,decision.status,decision.body);return false;
      };
      if(!adminPath&&!digest)return reply(res,401,{});
      if(url==='/api/v1/control/register'&&method==='POST'){
        if(digest===adminHash)return reply(res,403,{});
        // This endpoint accepts a random device credential over HTTPS and no device data.
        const r=await body(req,2);
        if(!keys(r,[]))return reply(res,400,{});
        return reply(res,register(digest),{});
      }
      if(url==='/api/v1/control/poll'&&method==='POST'){
        const d=db.prepare('SELECT * FROM device WHERE token_hash=? AND revoked=0').get(digest);
        if(!d)return reply(res,404,{});
        const r=await body(req);if(!validReport(r))return reply(res,400,{});
        const p=acceptPoll(d,r,digest,req.headers['x-oneprint-lan']);
        return p.status===200?reply(res,200,p.command,'text/plain'):reply(res,p.status,{});
      }
      if(url==='/api/v1/control/cups' || url==='/api/v1/control/cups/receipt') {
        const d=db.prepare('SELECT * FROM device WHERE token_hash=? AND revoked=0').get(digest);
        if(!d)return reply(res,404,{});
        if(url.endsWith('/receipt')&&method==='POST'){
          const r=await body(req);
          if(!keys(r,['id','sent'])||typeof r.id!=='string'||!taskId.test(r.id)||typeof r.sent!=='boolean')return reply(res,400,{});
          if(!db.prepare('SELECT 1 FROM device WHERE id=? AND token_hash=? AND revoked=0').get(d.id,digest))return reply(res,404,{});
          const row=db.prepare('SELECT state FROM cups_job WHERE id=? AND device=?').get(r.id,d.id);
          const state=r.sent?'usb_sent':'usb_unconfirmed';
          if(!row||!['converted',state].includes(row.state))return reply(res,409,{});
          db.prepare("UPDATE cups_job SET state=? WHERE id=? AND state='converted'").run(state,r.id);
          return reply(res,200,{ok:true});
        }
        if(url.endsWith('/receipt')||!['GET','POST'].includes(method))return reply(res,405,{});
        const snapshot=()=>{
          const current=db.prepare('SELECT seen,report FROM device WHERE id=? AND token_hash=? AND revoked=0').get(d.id,digest);
          if(!current?.report||now()-current.seen>=90000)return null;
          const r=JSON.parse(current.report);
          const {printer:p}=r;
          if(p.identity!==req.headers['x-printer-identity']||!r.boot||r.boot!==req.headers['x-device-boot']||String(r.usbGeneration)!==req.headers['x-usb-generation'])return null;
          return r;
        };
        const report=snapshot();
        const route=convert&&report?.cupsFallback&&cupsRoute(report,references());
        if(method==='GET')return reply(res,200,route?'ready':'unavailable','text/plain');
        if(!route)return reply(res,409,{error:'no_reviewed_driver'});
        if(converting)return reply(res,503,{error:'converter_busy'});
        converting=true;
        const abort=new AbortController();
        const stop=()=>abort.abort();
        res.once('close',stop);
        let job=null, stage='upload';
        const failJob=reason=>{
          if(job)transaction(()=>{
            if(db.prepare("UPDATE cups_job SET state='conversion_failed' WHERE id=? AND state='converting'").run(job).changes)
              db.prepare('INSERT OR REPLACE INTO cups_job_failure VALUES(?,?)').run(job,reason);
          });
        };
        try {
          job=randomUUID();
          db.prepare('INSERT INTO cups_job(id,device,identity,driver,state,at) VALUES(?,?,?,?,?,?)').run(job,d.id,report.printer.identity,route.id,'converting',now());
          db.prepare('DELETE FROM cups_job WHERE id IN (SELECT id FROM cups_job WHERE id!=? ORDER BY at DESC,id LIMIT -1 OFFSET 1999)').run(job);
          const pdf=await readPdf(req);
          if(!pdf){failJob('invalid_pdf');return reply(res,400,{error:'invalid_pdf'});}
          const latest=snapshot();
          const candidate=latest?.cupsFallback&&cupsRoute(latest,references());
          if(abort.signal.aborted){failJob('client_disconnected');return;}
          if(candidate?.id!==route.id||candidate.ppd!==route.ppd){failJob('connection_changed');return reply(res,409,{});}
          stage='convert';
          const output=await convert(route,pdf,abort.signal);
          const current=snapshot();
          const still=current?.cupsFallback&&cupsRoute(current,references());
          if(abort.signal.aborted)throw new CupsFailure('client_disconnected');
          if(still?.id!==route.id||still.ppd!==route.ppd)throw new CupsFailure('connection_changed');
          if(!looksLikePrint(route.id,output))throw new CupsFailure('output_invalid');
          transaction(()=>{
            db.prepare("UPDATE cups_job SET state='converted' WHERE id=?").run(job);
            db.prepare('UPDATE cups_candidate SET conversions=conversions+1 WHERE identity=?').run(report.printer.identity);
          });
          res.writeHead(200,{'Content-Type':'application/octet-stream','Content-Length':output.length,'Cache-Control':'no-store','X-Content-Type-Options':'nosniff','X-Job-ID':job,'X-Output-SHA256':digestBytes(output)});
          return res.end(output);
        } catch(error) {
          failJob(abort.signal.aborted?'client_disconnected':stage==='upload'?'upload_interrupted':conversionFailure(error));
          if(!res.destroyed&&!res.headersSent)return reply(res,502,{error:'conversion_failed'});
        } finally {res.off('close',stop);converting=false;}
        return;
      }
      if(url==='/api/v1/control/diagnostics'&&method==='POST'){
        const d=db.prepare('SELECT * FROM device WHERE token_hash=? AND revoked=0').get(digest);
        if(!d)return reply(res,404,{});
        const raw=await body(req,65536);
        if(!raw||typeof raw.id!=='string'||!taskId.test(raw.id))return reply(res,400,{});
        const t=db.prepare("SELECT state,expires FROM task WHERE id=? AND device=? AND kind='diag'").get(raw.id,d.id);
        if(!t)return reply(res,404,{});
        if(!['queued','dispatched'].includes(t.state)||t.expires<=now())return reply(res,409,{});
        if(raw.schema==='r6830-v1' && !validSnapshot(raw))return reply(res,400,{});
        const data=JSON.stringify(raw);
        if(data.length>60000)return reply(res,413,{});
        db.prepare('INSERT OR REPLACE INTO diagnostic VALUES(?,?,?,?)').run(raw.id,d.id,data,now());
        db.prepare("UPDATE task SET state='completed' WHERE id=? AND state IN ('queued','dispatched')").run(raw.id);
        audit('diagnostics',d.id,raw.id);
        return reply(res,200,{ok:true});
      }
      if(!adminPath)return reply(res,403,{});
      if(!authorized())return;
      if(url==='/api/v1/control/admin/cups'&&method==='GET'){
        db.prepare('DELETE FROM cups_job WHERE at<?').run(now()-30*86400000);
        db.prepare('DELETE FROM cups_candidate WHERE seen<?').run(now()-90*86400000);
        return reply(res,200,{profiles:db.prepare("SELECT identity,revision FROM cups_profile WHERE wire!='' ORDER BY revision DESC LIMIT 1000").all(),jobs:db.prepare('SELECT j.*,f.reason AS failure FROM cups_job j LEFT JOIN cups_job_failure f ON j.id=f.job ORDER BY j.at DESC,j.id LIMIT 100').all(),candidates:db.prepare('SELECT * FROM cups_candidate ORDER BY seen DESC LIMIT 100').all()});
      }
      if(url==='/api/v1/control/admin/hp_firmware'&&method==='GET'){
        if(!authorized())return;
        return reply(res,200,{files:hpFirmwareList()});
      }
      const hpFile=/^\/api\/v1\/control\/admin\/hp_firmware\/([a-f0-9]{64})$/.exec(url);
      if(hpFile&&method==='GET'){
        if(!authorized())return;
        const hit=hpFirmwareList().find(f=>f.sha256===hpFile[1]);
        if(!hit)return reply(res,404,{});
        return reply(res,200,readFileSync(hit.path),'application/octet-stream');
      }
      if(url==='/api/v1/control/admin/firmware'&&method==='POST'){
        if(!authorized())return;
        const type=String(req.headers['content-type']||'');
        if(!type.startsWith('application/octet-stream'))return reply(res,400,{error:'content_type'});
        let blob;
        try{blob=await rawBody(req,20*1024*1024);}catch(e){return reply(res,413,{error:'too_large'});}
        let pkg;
        try{pkg=validateOta(blob,await otaKey());}catch(e){return reply(res,400,{error:'invalid_firmware'});}
        const dir=join(dataDir,'ota','esp32s3-n16r8');
        mkdirSync(dir,{recursive:true});
        writeFileSync(join(dir,pkg.sha256+'.espota'),blob);
        audit('firmware_uploaded','',pkg.sha256);
        return reply(res,200,{ok:true,sha256:pkg.sha256,version:pkg.version});
      }
      if(url==='/api/v1/control/admin/firmware'&&method==='GET'){
        if(!authorized())return;
        const dir=join(dataDir,'ota','esp32s3-n16r8');
        let names=[];
        try{names=readdirSync(dir).filter(f=>f.endsWith('.espota'));}catch{}
        const firmware=names.map(f=>{
          const st=statSync(join(dir,f));
          let version='';
          try{
            const fd=openSync(join(dir,f),'r');const head=Buffer.alloc(76);
            try{readSync(fd,head,0,76,0);}finally{closeSync(fd);}
            if(head.subarray(0,8).toString()==='ESPSIGN1')version=head.subarray(8,40).toString('latin1').replace(/\0.*$/,'').replace(/[^\x20-\x7e]/g,'').trim();
          }catch{}
          return {sha:f.slice(0,-7),size:st.size,at:st.mtimeMs,version};
        }).sort((a,b)=>b.at-a.at);
        return reply(res,200,{firmware});
      }
      if(url==='/api/v1/control/admin/catalog_rules'&&method==='GET'){
        if(!authorized())return;
        return reply(res,200,{rules:db.prepare('SELECT vid,pid,driver,mfg,mdl,cmd FROM catalog_rule ORDER BY vid,pid').all()});
      }
            if(url==='/api/v1/control/admin/printers'&&method==='GET'){
        const list=db.prepare(`SELECT
          coalesce(json_extract(report,'$.printer.mfg'),'') AS mfg,
          coalesce(json_extract(report,'$.printer.mdl'),'') AS mdl,
          coalesce(json_extract(report,'$.printer.vid'),0) AS vid,
          coalesce(json_extract(report,'$.printer.pid'),0) AS pid,
          coalesce(json_extract(report,'$.printer.cmd'),'') AS cmd,
          coalesce(json_extract(report,'$.printer.driver'),'') AS driver,
          count(*) AS devices, max(seen) AS last_seen
          FROM device WHERE report IS NOT NULL
          GROUP BY 1,2,3,4,5,6 ORDER BY devices DESC, mdl`).all();
        return reply(res,200,{printers:list});
      }if(url==='/api/v1/control/admin/devices'&&method==='GET'){
        transaction(expire);
        db.prepare('DELETE FROM diagnostic WHERE created<?').run(now()-30*86400000);
        db.prepare('DELETE FROM device_lan WHERE device IN (SELECT id FROM device WHERE seen<?)').run(now()-7*86400000);
        db.prepare('UPDATE device SET report=NULL WHERE seen<?').run(now()-7*86400000);
        db.prepare("DELETE FROM task WHERE state NOT IN ('queued','dispatched','rebooting') AND created<?").run(now()-30*86400000);
        db.prepare('DELETE FROM print_evidence WHERE at<?').run(now()-30*86400000);
        const refs=references();
        // Latest diagnostic per device in one pass: the per-row lookup made this
        // an N+1 query that scanned the diagnostic table for every device.
        const latestDiagnostics=new Map(db.prepare(
          'SELECT d.id,d.device,d.created FROM diagnostic d JOIN '+
          '(SELECT device,MAX(created) AS created FROM diagnostic GROUP BY device) m '+
          'ON m.device=d.device AND m.created=d.created').all().map(r=>[r.device,{id:r.id,created:r.created}]));
        const devices=db.prepare('SELECT d.id,d.revoked,d.seen,d.report,l.ip AS lanIp,e.key,e.verdict,e.at AS verifiedAt FROM device d LEFT JOIN device_lan l ON l.device=d.id LEFT JOIN print_evidence e ON e.device=d.id WHERE d.report IS NOT NULL OR d.identified=1 ORDER BY d.id').all().map(({key,verdict,verifiedAt,...d})=>{
          const report=d.report?JSON.parse(d.report):null;
          const online=!d.revoked&&d.seen>0&&now()-d.seen<90000;
          const driverCheck=assess(report,refs,online?{device:d.id,key,verdict}:null);
          const adaptation=summarizeCheck(report,driverCheck,{online,revoked:d.revoked,cupsEnabled:!!convert,
            route:online&&convert&&report?cupsRoute(report,refs):null,verifiedAt});
          return {...d,online,report,driverCheck,adaptation,diagnosis:report?diagnose(report):null,diagnostic:latestDiagnostics.get(d.id)||null,proof:online&&canRecordPrint(driverCheck)?evidenceKey(d.id,report):null};
        });
        const at=now();
        const pending=db.prepare('SELECT id,seen FROM pending_device WHERE created>? ORDER BY seen DESC,id').all(at-PENDING_TTL)
          .map(p=>({...p,fresh:p.seen>at-PENDING_FRESH}));
        return reply(res,200,{devices,pending,tasks:db.prepare('SELECT id,device,kind,state,expires,created FROM task ORDER BY created DESC LIMIT 200').all(),audit:db.prepare('SELECT * FROM audit ORDER BY rowid DESC LIMIT 100').all()});
      }
      if(url.startsWith('/api/v1/control/admin/diagnostic')&&method==='GET'){
        const id=new URL(url,'http://x').searchParams.get('id');
        if(!id||!taskId.test(id))return reply(res,400,{});
        const row=db.prepare('SELECT id,device,created,body FROM diagnostic WHERE id=?').get(id);
        if(!row)return reply(res,404,{});
        return reply(res,200,row);
      }
      if(url!=='/api/v1/control/admin/action'||method!=='POST')return reply(res,404,{});
      const a=await body(req); if(!authorized())return; if(!a||typeof a.id!=='string'||!name.test(a.id))return reply(res,400,{});
      if(a.action==='approve_registration'){
        if(!/^op-[0-9a-f]{24}$/.test(a.id))return reply(res,400,{});
        const error=transaction(()=>{
          const at=now();
          const p=db.prepare('SELECT token_hash,seen FROM pending_device WHERE id=? AND created>?').get(a.id,at-PENDING_TTL);
          if(!p)return 'registration_missing';
          if(p.seen<=at-PENDING_FRESH)return 'registration_stale';
          if(db.prepare('SELECT count(*) AS n FROM device').get().n>=1000)return 'registration_capacity';
          if(!db.prepare('INSERT INTO device(id,token_hash) VALUES(?,?) ON CONFLICT DO NOTHING').run(a.id,p.token_hash).changes)return 'registration_missing';
          db.prepare('DELETE FROM pending_device WHERE id=?').run(a.id);
          audit('approve_registration',a.id);return null;
        });
        if(error)return reply(res,409,{error});
      }else if(a.action==='withdraw_cups_profile'){
        if(!validHash(a.id))return reply(res,400,{});
        if(!transaction(()=>{
          const p=db.prepare("SELECT wire FROM cups_profile WHERE identity=? AND wire!=''").get(a.id);
          if(!p)return false;
          db.prepare("UPDATE cups_profile SET wire='' WHERE identity=?").run(a.id);
          db.prepare("UPDATE task SET state='unconfirmed' WHERE kind='profile' AND state='dispatched' AND json_extract(payload,'$.wire')=?").run(p.wire);
          audit('cups_profile_withdrawn',a.id);return true;
        }))return reply(res,404,{});
      }else if(a.action==='approve_cups_profile'){
        if(!validHash(a.id)||typeof a.wire!=='string'||!/^[a-f0-9]{216}$/.test(a.wire))return reply(res,400,{});
        const wire=Buffer.from(a.wire,'hex'), rev=wire.readUInt32LE(4);
        const {verify}=await import('node:crypto');
        if(wire.subarray(0,4).toString()!=='OPP1'||!rev||wire.readUInt32LE(8)!==2||wire.subarray(12,44).toString('hex')!==a.id||
           !verify('sha256',wire.subarray(0,44),{key:await profileKey(),dsaEncoding:'ieee-p1363'},wire.subarray(44)))return reply(res,400,{});
        if(!authorized())return;
        const c=db.prepare("SELECT * FROM cups_candidate WHERE identity=? AND physical='passed'").get(a.id);
        const proven=c && !c.cmd && c.vid===0x04a9 && c.pid===0x183b && db.prepare("SELECT 1 FROM cups_job WHERE identity=? AND driver='canon-g3010-ivec' AND state='paper_verified'").get(a.id);
        if(!proven)return reply(res,409,{});
        const r=db.prepare('INSERT INTO cups_profile VALUES(?,?,?) ON CONFLICT(identity) DO UPDATE SET wire=excluded.wire,revision=excluded.revision WHERE excluded.revision>cups_profile.revision').run(a.id,a.wire,rev);
        if(!r.changes)return reply(res,409,{});
        audit('cups_profile_approved',a.id);
      }else if(a.action==='confirm_cups_print'){
        if(typeof a.job!=='string'||!taskId.test(a.job)||!['passed','failed'].includes(a.verdict))return reply(res,400,{});
        const j=db.prepare("SELECT identity,state FROM cups_job WHERE id=? AND device=?").get(a.job,a.id);
        if(!j||j.state!=='usb_sent')return reply(res,409,{});
        transaction(()=>{
          db.prepare('UPDATE cups_job SET state=? WHERE id=?').run(a.verdict==='passed'?'paper_verified':'paper_failed',a.job);
          db.prepare('UPDATE cups_candidate SET physical=? WHERE identity=?').run(a.verdict,j.identity);
          if(a.verdict==='failed') {
            const p=db.prepare("SELECT wire FROM cups_profile WHERE identity=? AND wire!=''").get(j.identity);
            if(p)db.prepare("UPDATE task SET state='unconfirmed' WHERE kind='profile' AND state='dispatched' AND json_extract(payload,'$.wire')=?").run(p.wire);
          }
          audit('cups_'+a.verdict,a.id,a.job);
        });
      }else if(['enroll','replace_enrollment'].includes(a.action)&&typeof a.enrollment==='string'&&hex.test(a.enrollment)){
        if(a.enrollment===adminHash)return reply(res,400,{});
        if(a.action==='enroll'){
          if(db.prepare('SELECT count(*) AS n FROM device').get().n>=1000)return reply(res,409,{});
          if(!transaction(()=>{
            if(!db.prepare('INSERT INTO device(id,token_hash,identified) VALUES(?,?,1) ON CONFLICT DO NOTHING').run(a.id,a.enrollment).changes)return false;
            db.prepare('DELETE FROM pending_device WHERE token_hash=?').run(a.enrollment);
            audit('enroll',a.id);return true;
          }))return reply(res,409,{});
        }else if(!transaction(()=>{
          if(db.prepare('SELECT 1 FROM device WHERE token_hash=?').get(a.enrollment))return false;
          if(!db.prepare('UPDATE device SET token_hash=?,seen=0,report=NULL,revoked=0 WHERE id=?').run(a.enrollment,a.id).changes)return false;
          db.prepare('DELETE FROM device_lan WHERE device=?').run(a.id);
          db.prepare("UPDATE task SET state='canceled' WHERE device=? AND state='queued'").run(a.id);
          db.prepare("UPDATE task SET state='unconfirmed' WHERE device=? AND state IN ('dispatched','rebooting')").run(a.id);
          db.prepare('DELETE FROM print_evidence WHERE device=?').run(a.id);
          db.prepare('DELETE FROM cups_job WHERE device=?').run(a.id);
          db.prepare('DELETE FROM pending_device WHERE token_hash=?').run(a.enrollment);
          audit('replace_enrollment',a.id);return true;
        }))return reply(res,409,{});
      }else if(a.action==='cancel'){
        if(typeof a.task!=='string'||!taskId.test(a.task))return reply(res,400,{});
        const canceled=transaction(()=>{
          expire();
          const r=db.prepare("UPDATE task SET state='canceled' WHERE device=? AND id=? AND state='queued'").run(a.id,a.task);
          if(r.changes)audit('cancel',a.id,a.task);
          return r.changes;
        });
        if(!canceled)return reply(res,409,{});
      }else if(a.action==='confirm_print'){
        if(!validHash(a.proof)||!['passed','failed'].includes(a.verdict))return reply(res,400,{});
        const d=db.prepare('SELECT seen,report FROM device WHERE id=? AND revoked=0').get(a.id);
        if(!d?.report||now()-d.seen>=90000)return reply(res,409,{});
        const report=JSON.parse(d.report);
        if(evidenceKey(a.id,report)!==a.proof || !canRecordPrint(assess(report,references())))return reply(res,409,{});
        transaction(()=>{
          db.prepare('INSERT INTO print_evidence VALUES(?,?,?,?) ON CONFLICT(device) DO UPDATE SET key=excluded.key, verdict=excluded.verdict, at=excluded.at').run(a.id,a.proof,a.verdict,now());
          audit(a.verdict==='passed'?'print_verified':'print_failed',a.id);
        });
      }else if(a.action==='unrevoke'){
        // Restore a mistakenly revoked device: it keeps its bearer and resumes
        // polling on the next cycle, without local re-enrollment.
        const restored=transaction(()=>{
          const r=db.prepare('UPDATE device SET revoked=0 WHERE id=? AND revoked=1').run(a.id);
          if(!r.changes)return false;
          audit('unrevoke',a.id);return true;
        });
        if(!restored)return reply(res,404,{});
      }else if(a.action==='delete'){
        if(!db.prepare('SELECT 1 FROM device WHERE id=?').get(a.id))return reply(res,404,{});
        transaction(()=>{
          for(const table of ['task','print_evidence','cups_job','diagnostic'])
            db.prepare(`DELETE FROM ${table} WHERE device=?`).run(a.id);
          db.prepare('DELETE FROM pending_device WHERE id=?').run(a.id);
          db.prepare('DELETE FROM device WHERE id=?').run(a.id);
          db.prepare('DELETE FROM device_lan WHERE device=?').run(a.id);
          audit('delete_device',a.id);return true;
        });
      }else if(a.action==='revoke'){
        const revoked=transaction(()=>{
          const r=db.prepare('UPDATE device SET revoked=1,report=NULL WHERE id=? AND revoked=0').run(a.id);
          db.prepare('DELETE FROM device_lan WHERE device=?').run(a.id);
          if(!r.changes)return false;
          db.prepare("UPDATE task SET state='canceled' WHERE device=? AND state='queued'").run(a.id);
          db.prepare("UPDATE task SET state='unconfirmed' WHERE device=? AND state IN ('dispatched','rebooting')").run(a.id);
          db.prepare('DELETE FROM print_evidence WHERE device=?').run(a.id);
          db.prepare('DELETE FROM cups_job WHERE device=?').run(a.id);
          audit('revoke',a.id);return true;
        });
        if(!revoked)return reply(res,404,{});
      }else if(a.action==='compose_catalog'){
        // The adapter key stays offline: this composes the exact OPC1 body so
        // the operator can sign it locally and paste the signed hex back.
        const entries=Array.isArray(a.entries)?a.entries:[];
        const version=Number(a.version);
        if(!Number.isInteger(version)||version<1||version>0xffffffff)return reply(res,400,{error:'version'});
        if(entries.length<1||entries.length>128)return reply(res,400,{error:'count'});
        const chunks=[];let total=16;
        for(const e of entries){
          const vid=parseInt(String((e&&e.vid)??''),16),pid=parseInt(String((e&&e.pid)??''),16);
          const fields=['id','mfg','mdl','cmd'].map(k=>Buffer.from(String((e&&e[k])??''),'utf8'));
          if(!Number.isInteger(vid)||vid<0||vid>0xffff||!Number.isInteger(pid)||pid<0||pid>0xffff)return reply(res,400,{error:'vid_pid'});
          if(!fields[0].length||fields.slice(0).some(f=>f.length>40))return reply(res,400,{error:'field'});
          if(!vid&&!pid&&!fields[2].length)return reply(res,400,{error:'model'});
          const head=Buffer.alloc(8);
          head.writeUInt16LE(vid,0);head.writeUInt16LE(pid,2);
          head[4]=fields[0].length;head[5]=fields[1].length;head[6]=fields[2].length;head[7]=fields[3].length;
          chunks.push(head,...fields);total+=8+fields.reduce((n,b)=>n+b.length,0);
        }
        const body=Buffer.concat([Buffer.from('OPC1','ascii'),Buffer.alloc(12),...chunks]);
        body.writeUInt32LE(version,4);body.writeUInt32LE(entries.length,8);body.writeUInt32LE(total,12);
        return reply(res,200,{payload:body.toString('hex'),version,count:entries.length,bytes:total});
      }else if(a.action==='catalog_rule'){
        const rule=a.rule||{};
        const vid=parseInt(String(rule.vid??''),16),pid=parseInt(String(rule.pid??''),16);
        const field=k=>String(rule[k]??'');
        if(!Number.isInteger(vid)||vid<0||vid>0xffff||!Number.isInteger(pid)||pid<0||pid>0xffff)return reply(res,400,{error:'vid_pid'});
        if(a.op==='delete'){
          db.prepare('DELETE FROM catalog_rule WHERE vid=? AND pid=?').run(vid,pid);
          audit('catalog_rule_deleted','','');
          return reply(res,200,{ok:true});
        }
        if(a.op!=='add')return reply(res,400,{});
        const driver=field('driver'),mfg=field('mfg'),mdl=field('mdl'),cmd=field('cmd');
        const bytes=s=>Buffer.byteLength(s,'utf8');
        if(!driver||bytes(driver)>40||bytes(mfg)>40||bytes(mdl)>40||bytes(cmd)>40)return reply(res,400,{error:'field'});
        if(!vid&&!pid&&!mdl)return reply(res,400,{error:'model'});
        db.prepare('INSERT INTO catalog_rule(vid,pid,driver,mfg,mdl,cmd,updated) VALUES(?,?,?,?,?,?,?) ON CONFLICT(vid,pid) DO UPDATE SET driver=excluded.driver,mfg=excluded.mfg,mdl=excluded.mdl,cmd=excluded.cmd,updated=excluded.updated').run(vid,pid,driver,mfg,mdl,cmd,now());
        audit('catalog_rule_saved','','');
        return reply(res,200,{ok:true});
      }else if(a.action==='publish_catalog'){
        // The private key stays offline: the operator uploads an already
        // signed OPC1 blob, this server only validates and serves it.
        if(typeof a.wire!=='string'||!/^[a-f0-9]+$/.test(a.wire)||a.wire.length%2)return reply(res,400,{});
        const blob=Buffer.from(a.wire,'hex');
        if(blob.length<80||blob.length>20000||blob.subarray(0,4).toString()!=='OPC1')return reply(res,400,{});
        const version=blob.readUInt32LE(4),count=blob.readUInt32LE(8),body=blob.readUInt32LE(12);
        if(!version||!count||count>128||body<16||body+64!==blob.length)return reply(res,400,{});
        let at=16;
        for(let i=0;i<count;i++){
          if(at+8>body)return reply(res,400,{});
          const il=blob[at+4],ml=blob[at+5],dl=blob[at+6],cl=blob[at+7];
          if(!il||il>40||ml>40||dl>40||cl>40)return reply(res,400,{});
          at+=8+il+ml+dl+cl;
          if(at>body)return reply(res,400,{});
        }
        if(at!==body)return reply(res,400,{});
        const {verify}=await import('node:crypto');
        if(!verify('sha256',blob.subarray(0,body),{key:await profileKey(),dsaEncoding:'ieee-p1363'},blob.subarray(body)))return reply(res,400,{});
        const sha256=createHash('sha256').update(blob).digest('hex');
        // Same version + same bytes is an idempotent re-publish; the same
        // version with different bytes, or a lower version, is rejected so
        // that a version always identifies exactly one catalog.
        const existing=db.prepare('SELECT sha256 FROM catalog WHERE version=?').get(version);
        if(existing)return existing.sha256===sha256?reply(res,200,{ok:true,idempotent:true}):reply(res,409,{error:'version_conflict'});
        const latest=db.prepare('SELECT max(version) AS v FROM catalog').get().v;
        if(latest&&version<latest)return reply(res,409,{error:'version_regression'});
        mkdirSync(catalogDir,{recursive:true});
        writeFileSync(join(catalogDir,sha256+'.bin'),blob);
        db.prepare('INSERT INTO catalog(version,sha256,size,created) VALUES(?,?,?,?)').run(version,sha256,blob.length,now());
        audit('catalog_published','','');
      }else if(a.action==='diagnostics'){
        if(!db.prepare('SELECT 1 FROM device WHERE id=? AND revoked=0').get(a.id))return reply(res,404,{});
        transaction(expire);
        if(db.prepare("SELECT 1 FROM task WHERE device=? AND kind='diag' AND state IN ('queued','dispatched') LIMIT 1").get(a.id))return reply(res,409,{});
        const id=randomUUID();
        db.prepare('INSERT INTO task VALUES(?,?,?,?,?,?,?)').run(id,a.id,'diag','{}','queued',now()+3600000,now());
        audit('diag',a.id,id);
      }else if(a.action==='firmware_delete'){
        if(typeof a.sha256!=='string'||!hex.test(a.sha256))return reply(res,400,{});
        const file=join(dataDir,'ota','esp32s3-n16r8',a.sha256+'.espota');
        if(!existsSync(file))return reply(res,404,{});
        const active=db.prepare("SELECT 1 FROM task WHERE kind='ota' AND state IN ('queued','dispatched','rebooting') AND json_extract(payload,'$.sha256')=?").get(a.sha256);
        if(active)return reply(res,409,{error:'firmware_in_use'});
        unlinkSync(file);
        audit('firmware_deleted','',a.sha256);
        return reply(res,200,{ok:true});
      }else{
        const d=db.prepare('SELECT * FROM device WHERE id=? AND revoked=0').get(a.id);if(!d||!d.report)return reply(res,404,{});
        const r=JSON.parse(d.report);let p,kind;
        if(a.action==='ota'&&typeof a.sha256==='string'&&hex.test(a.sha256)&&r.allowOta&&r.otaValid){
          p=validateOta(await boundedRead(join(dataDir,'ota','esp32s3-n16r8',`${a.sha256}.espota`),OTA_MAX),await otaKey());if(p.sha256!==a.sha256||!newer(p.version,r.version))return reply(res,400,{});kind='ota';
        }else if(a.action==='dl'&&r.allowProfile&&typeof a.sha256==='string'&&hex.test(a.sha256)){
          const hit=hpFirmwareList().find(f=>f.sha256===a.sha256);
          if(!hit)return reply(res,404,{error:'firmware_missing'});
          p={sha256:hit.sha256,size:hit.size};kind='dl';
        }else if(a.action==='profile'&&r.allowProfile&&typeof a.wire==='string'&&/^[a-f0-9]{216}$/.test(a.wire)){
          const wire=Buffer.from(a.wire,'hex');const {verify}=await import('node:crypto');
          const selector=wire.readUInt32LE(8), pr=r.printer;
          const samsung=selector<=1&&pr.vid===0x04e8&&pr.pid===0x3297&&['generic-spl2','samsung-ml191x-252x'].includes(pr.driver);
          const restoreCanon=selector===0&&r.cupsFallback&&pr.vid===0x04a9&&pr.pid===0x183b&&!pr.cmd&&
            pr.driver==='canon-g3010-ivec'&&r.diagnostics.claimed&&r.diagnostics.vid===pr.vid&&r.diagnostics.pid===pr.pid&&identityFor(pr)===pr.identity;
          if(wire.subarray(0,4).toString()!=='OPP1'||!wire.readUInt32LE(4)||(!samsung&&!restoreCanon)||wire.subarray(12,44).toString('hex')!==pr.identity||!verify('sha256',wire.subarray(0,44),{key:await profileKey(),dsaEncoding:'ieee-p1363'},wire.subarray(44)))return reply(res,400,{});
          p={wire:a.wire,identity:pr.identity};kind='profile';
        }else return reply(res,400,{});
        if(!authorized())return;
        const latest=db.prepare('SELECT * FROM device WHERE id=? AND revoked=0').get(a.id);
        if(!latest||latest.token_hash!==d.token_hash||!latest.report||now()-latest.seen>7*86400000)return reply(res,404,{});
        const current=JSON.parse(latest.report);
        if(kind==='ota'&&(!current.allowOta||!current.otaValid||!newer(p.version,current.version))||kind==='profile'&&(!current.allowProfile||current.printer.identity!==p.identity)||kind==='dl'&&!current.allowProfile)return reply(res,409,{});
        transaction(expire);
        if(db.prepare("SELECT id FROM task WHERE device=? AND state IN ('queued','dispatched','rebooting') AND expires>? LIMIT 1").get(a.id,now()))return reply(res,409,{});
        const id=randomUUID();db.prepare('INSERT INTO task VALUES(?,?,?,?,?,?,?)').run(id,a.id,kind,JSON.stringify(p),'queued',now()+3600000,now());audit(kind,a.id,id);
      }
      return reply(res,200,{ok:true});
    }catch(e){console.error('request failed:',e);if(!res.headersSent)reply(res,400,{error:'request_rejected'});else res.destroy();}
  });server.maxConnections=64;server.on('close',()=>db.close());return server;
}
if(process.argv[1]&&fileURLToPath(import.meta.url)===resolve(process.argv[1]))control({dbPath:process.env.CONTROL_DB||'/state/control.sqlite',adminHash:process.env.CONTROL_ADMIN_HASH,dataDir:process.env.DATA_DIR||'/data'}).listen(8080,'0.0.0.0');
