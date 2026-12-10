import {createHash} from 'node:crypto';
import {constants, openSync, readSync, closeSync, fstatSync} from 'node:fs';

export const revision = '2026-12-08.1';
const canon = /^(?:canon\s+)?(?:pixma\s+)?g(?:3010|3012|3110|3111|3410|3510|3610|3810|3910|3915)(?:\s+series)?$/i;
const hp = /^(?:(?:hp|hewlett-packard)\s+)?(?:laserjet\s+(?:professional\s+|pro\s+)?)?(?:mfp\s+)?m(?:125(?:a|r|s|nr|nw|rnw)?|126(?:a|nw)?|125\s*[-/]\s*m?126)(?:\s+series)?$/i;
const specs = Object.freeze({
  'canon-g3010-ivec': {label:'Canon G3010 series', family:'04a9:183b', protocol:'IVEC/PWG', signature:'IVEC/PWG:A4:600:4800x6826:sRGB:stationery',
    hash:'4b74031295cc711197cb69f24de1ef9dbb6f04a730b95aa717943c7d2ffe7ccd', bytes:8792,
    ppd:'canong3010.ppd', source:'Canon CN IJ 5.60 / G3010 PPD'},
  'hp-laserjet-m125-m126': {label:'HP LaserJet Pro MFP M125/M126', family:'03f0:222a', protocol:'PCLmS',
    signature:'PCLmS:A4:600:gray:RLE:64:stationery', hash:'19970d41678d621e359eb9b815db24c9e293f096557ef927474112b5e12eb167', bytes:653411,
    ppd:'hp-laserjet_pro_mfp_m126a.ppd', source:'HP HPLIP hpcups / M126a PPD'},
});
export const driverSpecs = specs;
const digest = value => createHash('sha256').update(value).digest('hex');
export const validHash = v => typeof v === 'string' && /^[0-9a-f]{64}$/.test(v);
export const identityFor = p => digest(`${p.vid.toString(16).padStart(4,'0')}:${p.pid.toString(16).padStart(4,'0')}\n${p.mfg}\n${p.mdl}\n${p.cmd}`);
const cmds = s => s.toUpperCase().split(',').map(x=>x.trim());

// Empty reference file, unsupported model or a stale validation revision is not
// evidence of incompatibility. Only exact reviewed protocol signatures pass.
export function readReferences(path) {
  if (!path) return {};
  let fd;
  try {
    // On Linux, opening a FIFO for reading normally waits for a writer.
    fd = openSync(path, constants.O_RDONLY | (constants.O_NONBLOCK ?? 0));
    const st = fstatSync(fd);
    if (!st.isFile() || st.size < 1 || st.size > 8192) return {};
    // Loop on short reads. An extra byte catches concurrent file growth.
    const b = Buffer.alloc(8193);
    let n = 0;
    while (n < b.length) {
      const got = readSync(fd,b,n,b.length-n,null);
      if (!got) break;
      n += got;
    }
    if (n !== st.size) return {};
    const ref = JSON.parse(b.toString('utf8',0,n));
    if (ref?.revision !== revision || !ref.drivers || typeof ref.drivers !== 'object' || Array.isArray(ref.drivers)) return {};
    return Object.fromEntries(Object.entries(specs).flatMap(([id,spec]) => {
      const entry = ref.drivers[id];
      return matchesReference(entry,spec) ? [[id,entry]] : [];
    }));
  } catch { return {}; }
  finally { if (fd !== undefined) closeSync(fd); }
}

const matchesReference = (ref,spec) => ref?.signature === spec.signature && validHash(ref.ppdSha256) && validHash(ref.outputSha256);
export const canRecordPrint = check => ['software_verified','fixture_pass'].includes(check.driver);

export function assess(report, refs = {}, physical = null) {
  const out = {revision, connection:'not_claimed', model:'unknown', driver:'unknown', cups:'not_available', scan:'unknown', physical:'unverified'};
  if (!report?.diagnostics?.claimed) return out;
  const {printer:p, diagnostics:d} = report;
  out.connection = 'claimed';
  out.scan = report.scanner === true ? 'available' : report.scanner === false ? 'unavailable' : 'unknown';
  if (p.vid !== d.vid || p.pid !== d.pid || p.driver !== d.driver || identityFor(p) !== p.identity)
    return {...out, connection:'inconsistent', reason:'snapshot_conflict'};
  const language = cmds(p.cmd);
  let expected, consistent, protocol;
  if (p.vid === 0x04a9 && p.pid === 0x183b) {
    expected = 'canon-g3010-ivec';
    consistent = (!p.mfg || /^(?:canon|canon inc\.)$/i.test(p.mfg)) && (!p.mdl || canon.test(p.mdl));
    protocol = language.includes('IVEC');
  } else if (p.vid === 0x03f0 && p.pid === 0x222a) {
    expected = 'hp-laserjet-m125-m126';
    consistent = (!p.mfg || /^(hp|hewlett[- ]packard)$/i.test(p.mfg)) && (!p.mdl || hp.test(p.mdl));
    protocol = !p.cmd || language.some(x=>['PCLM','PCL-M','PCLMS'].includes(x));
  } else {
    out.driver = p.driver ? 'unreviewed' : 'not_selected';
    return out;
  }
  const spec = specs[expected];
  Object.assign(out, {expected, family:spec.label, protocol:spec.protocol, source:spec.source, protocolEvidence:!p.cmd?'missing':protocol?'reported':'conflicting'});
  if (!consistent) return {...out, model:'conflict', reason:'identity_conflict'};
  out.model = 'family'; // never imply exact retail suffix from a shared PID
  if (!protocol) return {...out, driver:p.cmd?'conflict':'insufficient', reason:'protocol_evidence'};
  const ref = refs[expected];
  if (matchesReference(ref,spec)) out.cups = 'reference_pass';
  if (p.driver !== expected) return {...out, driver:p.driver?'mismatch':'not_selected', reason:'driver_selection'};
  out.driver = 'selected';
  if (!report.probe) return out;
  if (report.probe.hash !== spec.hash || report.probe.bytes !== spec.bytes)
    return {...out, driver:'probe_mismatch', reason:'fixture_digest'};
  out.driver = out.cups === 'reference_pass' ? 'software_verified' : 'fixture_pass';
  if (physical?.key && physical.key === evidenceKey(physical.device,report)) out.physical = physical.verdict;
  return out;
}

export function evidenceKey(device,report) {
  return device && report?.diagnostics?.claimed && report.boot && Number.isInteger(report.usbGeneration) && report.probe ? digest(JSON.stringify([
    revision, device, report.version, report.boot, report.usbGeneration, report.printer.identity, report.printer.driver,
    report.probe.hash, report.probe.bytes,
  ])) : null;
}

// Presentation-only summary; not used to authorize conversion or maintenance.
export function summarizeCheck(report, check, {online, revoked, cupsEnabled, route, verifiedAt = null}) {
  let fallback = 'not_applicable';
  if (online && !revoked && report?.diagnostics?.claimed && (!report.printer.driver || route?.local) && check.connection === 'claimed' && check.model !== 'conflict') {
    fallback = !cupsEnabled ? 'disabled' : !route ? 'no_reviewed_route' : !report.cupsFallback ? 'consent_required' :
      !report.boot || !Number.isInteger(report.usbGeneration) ? 'update_required' : route.local ? 'eligible_mismatch' : 'eligible';
  }
  let level, next;
  if (revoked) [level,next] = ['revoked','register_again'];
  else if (!report) [level,next] = ['no_report','await_report'];
  else if (!online) [level,next] = ['stale','await_report'];
  else if (check.connection === 'inconsistent' || check.model === 'conflict' || ['conflict','mismatch','probe_mismatch'].includes(check.driver))
    [level,next] = ['conflict','review_conflict'];
  else if (check.connection !== 'claimed') [level,next] = ['disconnected','check_usb'];
  else if (check.physical === 'failed') [level,next] = ['paper_failed','review_paper'];
  else if (check.physical === 'passed') [level,next] = ['paper_verified','monitor'];
  else if (check.driver === 'software_verified') [level,next] = ['software_verified','verify_paper'];
  else if (check.driver === 'fixture_pass') [level,next] = ['fixture_verified','review_reference'];
  else if (check.driver === 'selected') [level,next] = ['selected','await_probe'];
  else if (check.driver === 'unreviewed') [level,next] = ['unreviewed','review_driver'];
  else if (check.driver === 'insufficient') [level,next] = ['protocol_unknown','review_protocol'];
  else [level,next] = ['unmatched','review_driver'];
  return {level,next,fallback,verifiedAt:online && ['passed','failed'].includes(check.physical) ? verifiedAt : null};
}
