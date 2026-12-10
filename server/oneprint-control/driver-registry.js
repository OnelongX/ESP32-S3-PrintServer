import {readFileSync,readdirSync} from 'node:fs';
import {dirname,join} from 'node:path';
import {fileURLToPath} from 'node:url';
import {driverSpecs, identityFor} from './driver-check.js';

// Cloud driver registry. This is intentionally data, not a chain of `if`
// statements in the HTTP handler: new printers, vendor PPDs and reviewed
// conversion artifacts must be addable without editing request routing.
//
// tier 0: standard IPP/PWG (not converted through CUPS)
// tier 1: exact vendor PPD/driver
// tier 2: open-source family driver (e.g. brlaser/HPLIP)
// tier 3: reviewed generic PDL fallback
// tier 4: observation only; record a candidate and do not print
function loadManifests() {
  const dir=join(dirname(fileURLToPath(import.meta.url)),'drivers');
  return Object.freeze(readdirSync(dir).sort().map(name => {
    const entry=JSON.parse(readFileSync(join(dir,name,'manifest.json'),'utf8'));
    if(typeof entry.id!=='string'||!Number.isInteger(entry.tier)||entry.tier<0||entry.tier>4||
       !['reviewed','candidate','observe','disabled'].includes(entry.status)||!entry.match||
       !Number.isInteger(entry.match.vid)||!Number.isInteger(entry.match.pid)||
       typeof entry.match.mfg!=='string'||typeof entry.match.mdl!=='string'||!Array.isArray(entry.match.commands)||(entry.worker!==undefined&&typeof entry.worker!=='string'))
      throw Error(`invalid driver manifest ${name}`);
    return Object.freeze({...entry,worker:entry.worker||'default',match:Object.freeze({...entry.match,
      mfg:new RegExp(entry.match.mfg,'i'),mdl:new RegExp(entry.match.mdl,'i')})});
  }).sort((a,b)=>a.tier-b.tier||a.id.localeCompare(b.id)));
}
export const REGISTRY = loadManifests();

const tierNames = Object.freeze(['standard', 'vendor', 'open-source', 'generic', 'observe']);
const commandSet = value => (value || '').split(',').map(s => s.trim().toUpperCase()).filter(Boolean);

function matches(entry, printer) {
  const m = entry.match;
  if (printer.vid !== m.vid || printer.pid !== m.pid) return false;
  if (!m.mfg.test(printer.mfg || '')) return false;
  if (!m.mdl.test(printer.mdl || '')) return false;
  if (!printer.cmd) return true;
  const have = commandSet(printer.cmd);
  return m.commands.some(c => have.includes(c));
}

function referenceFor(entry, refs) {
  const spec = driverSpecs[entry.id];
  const ref = refs?.[entry.id];
  return !!spec && !!ref && ref.signature === spec.signature &&
    /^[0-9a-f]{64}$/.test(ref.ppdSha256 || '') &&
    /^[0-9a-f]{64}$/.test(ref.outputSha256 || '');
}

// Pure matching function used by the admin/control plane. It never runs a
// printer command and never returns an unreviewed conversion as usable.
export function matchDrivers(report, refs = {}) {
  const p = report?.printer, d = report?.diagnostics;
  if (!p || !d?.claimed || p.driver !== d.driver || !p.vid || !p.pid ||
      p.vid !== d.vid || p.pid !== d.pid || p.identity !== identityFor(p)) return [];
  return REGISTRY.filter(entry => matches(entry, p)).map(entry => {
    const reference = referenceFor(entry, refs);
    return {
      id: entry.id,
      tier: entry.tier,
      tierName: tierNames[entry.tier],
      vendor: entry.vendor,
      protocol: entry.protocol,
      status: entry.status,
      reference,
      usable: entry.status === 'reviewed' && reference,
      reason: !reference ? 'no_reviewed_reference' : entry.status !== 'reviewed' ? 'not_reviewed' : 'ready',
    };
  }).sort((a, b) => a.tier - b.tier || Number(b.usable) - Number(a.usable));
}

export function workerFor(id) {
  return REGISTRY.find(entry => entry.id === id)?.worker || 'default';
}

export function registryRows() {
  return REGISTRY.map(entry => ({
    id: entry.id, tier: entry.tier, tierName: tierNames[entry.tier],
    vendor: entry.vendor, protocol: entry.protocol, status: entry.status, worker: entry.worker,
    physical: entry.physical || 'unverified', revision: entry.revision || 1,
  }));
}

export function referenceStatus(refs = {}) {
  return Object.fromEntries(REGISTRY.map(entry => [entry.id, referenceFor(entry, refs)]));
}

