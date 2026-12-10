import {createHash} from 'node:crypto';
import {request} from 'node:http';
import {driverSpecs, identityFor, validHash} from './driver-check.js';

export const cupsInputMax = 2 * 1024 * 1024;
export const cupsOutputMax = 4 * 1024 * 1024;
const family = /^(?:canon\s+)?(?:pixma\s+)?g(?:3010|3012|3110|3111|3410|3510|3610|3810|3910|3915)(?:\s+series)?$/i;

// Reviewed conversion routes. Adding a family is one table entry plus its
// reference signature on the server; the device needs no firmware change.
// A shared VID/PID alone is never enough, and a contradictory command set is
// not an invitation to guess.
export const conversionRoutes = [
  {
    id: 'canon-g3010-ivec',
    vid: 0x04a9, pid: 0x183b,
    mfg: /^(canon|canon inc\.)$/i,
    mdl: family,
    cmd: ['IVEC'],
    cmdOptional: true,
  },
  {
    id: 'hp-laserjet-m125-m126',
    vid: 0x03f0, pid: 0x222a,
    mfg: /^(hp|hewlett[- ]packard)$/i,
    mdl: /^(?:hp\s+)?laserjet\s+pro\s+mfp\s+m126a$/i,
    cmd: ['PCLMS'],
    cmdOptional: false,
  },
];

const hasCmd = (cmd, tokens) => (cmd || '').split(',').some(c => tokens.includes(c.trim().toUpperCase()));

export function cupsRoute(report, refs) {
  const p = report?.printer, d = report?.diagnostics;
  if (!p || !d?.claimed || p.driver || d.driver || !p.vid || !p.pid ||
      p.vid !== d.vid || p.pid !== d.pid || p.identity !== identityFor(p)) return null;
  const rule = conversionRoutes.find(r => r.vid === p.vid && r.pid === p.pid &&
    r.mfg.test(p.mfg) && r.mdl.test(p.mdl) &&
    (r.cmdOptional ? !p.cmd || hasCmd(p.cmd, r.cmd) : hasCmd(p.cmd, r.cmd)));
  const spec = rule && driverSpecs[rule.id];
  const ref = rule && refs?.[rule.id];
  return spec && ref?.signature === spec.signature && validHash(ref.ppdSha256) && validHash(ref.outputSha256)
    ? {id: rule.id, ppd: ref.ppdSha256} : null;
}

export async function readPdf(req) {
  const n = Number(req.headers['content-length']);
  if (req.headers['content-type'] !== 'application/pdf' || !Number.isSafeInteger(n) || n < 8 || n > cupsInputMax) return null;
  const b = Buffer.alloc(n);
  let at = 0;
  for await (const chunk of req) {
    if (at + chunk.length > n) return null;
    chunk.copy(b, at);
    at += chunk.length;
  }
  return at === n && b.subarray(0,5).equals(Buffer.from('%PDF-')) ? b : null;
}

export const digestBytes = b => createHash('sha256').update(b).digest('hex');

export function looksLikePrint(id, b) {
  if (!Buffer.isBuffer(b) || b.length < 100 || b.length > cupsOutputMax) return false;
  if (id === 'canon-g3010-ivec')
    return b.subarray(0, 2048).includes('<ivec:operation>StartJob</ivec:operation>') &&
      b.subarray(-2048).includes('<ivec:operation>EndJob</ivec:operation>') && b.includes('RaS2');
  if (id === 'hp-laserjet-m125-m126')
    return b.subarray(0, 2048).includes('%PCLm 1.0') && b.includes('%  PCLmS-Job-Ticket') &&
      /%%EOF\s*$/.test(b.subarray(-128).toString('latin1'));
  return false;
}

// Only fixed diagnostic codes cross the persistence boundary. Never save
// subprocess stderr, request contents, socket paths, or exception messages.
const failureCodes=new Set(['invalid_pdf','upload_interrupted','connection_changed','client_disconnected','worker_unavailable','worker_busy','reference_mismatch','worker_rejected','worker_timeout','worker_failed','output_invalid','server_interrupted']);
export class CupsFailure extends Error {
  constructor(code) { super('CUPS conversion failed'); this.code=failureCodes.has(code)?code:'worker_failed'; }
}
export function conversionFailure(error) {
  return error instanceof CupsFailure && failureCodes.has(error.code)?error.code:'worker_failed';
}
const workerStatus = Object.freeze({400:'invalid_pdf',404:'worker_rejected',409:'reference_mismatch',422:'output_invalid',503:'worker_busy',504:'worker_timeout'});

export function workerClient(socketPath) {
  if (!socketPath) return null;
  return (route, pdf, signal) => new Promise((resolve, reject) => {
    const fail=code=>reject(new CupsFailure(code));
    const req = request({socketPath, agent:false, method:'POST', path:`/${route.id}`, signal,
      headers:{'Content-Type':'application/pdf','Content-Length':pdf.length,'X-PPD-SHA256':route.ppd}}, res => {
      const n=Number(res.headers['content-length']);
      if(res.statusCode!==200){fail(workerStatus[res.statusCode]||'worker_failed');res.destroy();return;}
      if(!Number.isSafeInteger(n)||n<100||n>cupsOutputMax){fail('output_invalid');res.destroy();return;}
      let at=0; const out=Buffer.alloc(n);
      res.on('data', b=>{if(at+b.length>n){fail('output_invalid');res.destroy();}else {b.copy(out,at);at+=b.length;}});
      res.on('error',()=>fail('output_invalid'));
      res.on('close',()=>{if(!res.complete)fail('output_invalid');});
      res.on('end',()=>at===n?resolve(out):fail('output_invalid'));
    });
    req.setTimeout(50000,()=>{fail('worker_timeout');req.destroy();});
    req.on('error',error=>fail(['ENOENT','ECONNREFUSED','EACCES','EPERM'].includes(error.code)?'worker_unavailable':'worker_failed'));
    req.end(pdf);
  });
}
