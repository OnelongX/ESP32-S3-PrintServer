// Scanning. Kept scans (started here, from another browser, or with the
// device's button) are read while they are scanned by every open page, which
// shows them growing and saves the finished JPEG to Files. 600 dpi pages may
// not fit the device's memory, so they are streamed to the browser that asked.

import { displayError, scanResponse, scanResponseCanceled } from './zh';
import * as db from './db';
import { device, onState, type ScanState } from './device.svelte';
import { addFile, stamp, storedFile, type StoredFile } from './files.svelte';
import { toast } from './ui.svelte';

export type ScanPaper = 'a4' | 'letter' | 'card';

export interface ScanOptions {
  gray?: boolean;
  clean?: boolean;
  adf?: boolean;
}

function scanQuery(paper: ScanPaper, dpi: number, opts?: ScanOptions): string {
  const q = new URLSearchParams({ paper, dpi: String(dpi) });
  if (opts?.gray) q.set('gray', '1');
  if (opts?.clean) q.set('clean', '1');
  if (opts?.adf) q.set('source', 'adf');
  return q.toString();
}

function authHeaders(): Record<string, string> {
  try {
    const token = localStorage.getItem('lanToken');
    return token ? { 'X-Print-Token': token } : {};
  } catch {
    return {};
  }
}

async function fetchAuth(url: string, init: RequestInit): Promise<Response> {
  let headers = { ...authHeaders(), ...(init.headers as Record<string, string> | undefined) };
  let r = await fetch(url, { ...init, headers });
  if (r.status === 401 && typeof window !== 'undefined' && typeof window.prompt === 'function') {
    const entered = window.prompt('此设备已启用局域网访问口令，请输入口令：');
    if (entered && entered.trim()) {
      const clean = entered.trim();
      try {
        localStorage.setItem('lanToken', clean);
      } catch {
        /* ignore */
      }
      headers = { ...headers, 'X-Print-Token': clean };
      r = await fetch(url, { ...init, headers });
    }
  }
  return r;
}

class ScanUi {
  preview = $state(''); // object URL of the (partial) JPEG being shown
  previewId = $state('');
  received = $state(0);
  streaming = $state(false); // a 600 dpi stream to this page
  streamLines = $state(0);
  error = $state('');
  retryId = $state('');
  lastFile = $state.raw<StoredFile | null>(null); // the newest scan saved here
}
export const scanUi = new ScanUi();

const POLL_MS = 1200;

let following = ''; // the kept scan this page reads
const waiters = new Map<string, ((f: StoredFile | null) => void)[]>();

// Resolves with the file once the scan `id` is in Files (null if it failed).
export function whenSaved(id: string): Promise<StoredFile | null> {
  return new Promise((resolve) => {
    const w = waiters.get(id) || [];
    w.push(resolve);
    waiters.set(id, w);
  });
}

function settle(id: string, f: StoredFile | null) {
  for (const fn of waiters.get(id) || []) fn(f);
  waiters.delete(id);
}

async function imported(): Promise<string[]> {
  return (await db.kvGet<string[]>('importedScans')) || [];
}

async function markImported(id: string) {
  const list = await imported();
  if (!list.includes(id)) await db.kvSet('importedScans', [...list.slice(-49), id]);
}

function setPreview(parts: BlobPart[], id: string) {
  const old = scanUi.preview;
  scanUi.preview = URL.createObjectURL(new Blob(parts, { type: 'image/jpeg' }));
  scanUi.previewId = id;
  if (old) setTimeout(() => URL.revokeObjectURL(old), 3000);
}

function scanName() {
  return `扫描件 ${stamp()}.jpg`;
}

// Saves a kept scan once per browser; fresh: this tab stored it.
async function save(id: string, blob: Blob): Promise<{ file: StoredFile | null; fresh: boolean }> {
  const fid = `scan-${id}`;
  if ((await imported()).includes(id)) return { file: await storedFile(fid), fresh: false };
  try {
    const f = await addFile({ id: fid, name: scanName(), blob, source: 'scan', scanId: id });
    await markImported(id);
    scanUi.lastFile = f;
    return { file: f, fresh: true };
  } catch (e) {
    if ((e as DOMException).name !== 'ConstraintError') throw e;
    await markImported(id); // another tab of this browser saved it
    const f = await storedFile(fid);
    if (f) scanUi.lastFile = f;
    return { file: f, fresh: false };
  }
}

export function scanUrl(id: string) {
  return `/scan/last.jpg?id=${encodeURIComponent(id)}`;
}

// Only retry GETs. Keep the same offset until the whole body is received.
async function readPart(id: string, from: number) {
  for (let attempt = 0; following === id; attempt++) {
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 20000);
    try {
      const r = await (attempt === 0 ? fetchAuth : fetch)(`${scanUrl(id)}&from=${from}`, {
        cache: 'no-store', headers: authHeaders(), signal: controller.signal,
      });
      if (r.ok) {
        const bytes = new Uint8Array(await r.arrayBuffer());
        if (r.headers.has('Content-Length') && Number(r.headers.get('Content-Length')) !== bytes.length)
          throw new Error('收到的扫描件不完整');
        return { state: r.headers.get('X-Scan-State') || 'done', bytes };
      }
      if (r.status < 500) return { status: r.status };
      throw new Error(`设备暂时无法提供扫描件（HTTP ${r.status}）`);
    } catch (e) {
      if (attempt >= 2) throw e;
    } finally {
      clearTimeout(timeout);
    }
    await new Promise((resolve) => setTimeout(resolve, POLL_MS * (attempt + 1)));
  }
}

export function retryScan(id: string) {
  if (id && scanUi.retryId === id && device.scan?.last_id === id) void follow(id);
}

// Reads a kept scan as it grows, then saves it.
async function follow(id: string) {
  if (following === id) return;
  if (following) settle(following, null);
  following = id;
  scanUi.error = '';
  scanUi.retryId = '';
  scanUi.received = 0;
  scanUi.lastFile = null;
  const parts: BlobPart[] = [];
  let from = 0;
  let state = 'scanning';
  let saving = false;
  try {
    for (;;) {
      const part = await readPart(id, from);
      if (!part || following !== id) return;
      if (!part.bytes) {
        if (part.status === 404) throw new Error('设备已不再保留这份扫描件');
        throw new Error(`读取扫描件失败（HTTP ${part.status}）`);
      }
      state = part.state;
      const b = part.bytes;
      if (b.length) {
        parts.push(b);
        from += b.length;
        scanUi.received = from;
        setPreview(parts, id);
      }
      if (state !== 'scanning') break;
      await new Promise((res) => setTimeout(res, POLL_MS));
      if (following !== id) return;
    }
    if (state === 'done') {
      if (!from) throw new Error('设备返回了空文件');
      saving = true;
      const { file, fresh } = await save(id, new Blob(parts, { type: 'image/jpeg' }));
      if (fresh) toast('扫描件已保存到本地文件', 'ok');
      settle(id, file);
    } else {
      settle(id, null);
    }
  } catch (e) {
    if (following !== id) return;
    scanUi.retryId = id;
    scanUi.error = saving
      ? `已收到扫描件，未能保存到本地：${displayError(e, '请检查浏览器存储权限或打开原图')}`
      : `扫描件接收失败：${displayError(e, '请重新接收扫描件')}`;
    settle(id, null);
  } finally {
    if (following === id) following = '';
  }
}

async function check(st: ScanState | null) {
  if (!st || st.state === 'waiting') return;
  if (st.mode === 'last' && st.id && (st.state === 'scanning' || (st.state === 'done' && st.last_id === st.id))) {
    if (following === st.id || scanUi.retryId === st.id) return;
    if (st.state === 'scanning') {
      void follow(st.id);
    } else if (st.recent) {
      try {
        if (!(await imported()).includes(st.id) && device.scan?.id === st.id && scanUi.retryId !== st.id) void follow(st.id);
      } catch (e) {
        if (device.scan?.id !== st.id || following === st.id) return;
        scanUi.retryId = st.id;
        scanUi.error = `无法保存扫描件：${displayError(e, '浏览器存储不可用')}`;
        settle(st.id, null);
      }
    }
  } else if (st.mode === 'last' && st.id && st.state !== 'scanning') {
    settle(st.id, null); // failed or canceled
  }
}

export function initScanSync() {
  return onState(() => { void check(device.scan); });
}

export async function startKept(paper: ScanPaper, dpi: number, opts?: ScanOptions): Promise<string | null> {
  scanUi.error = '';
  const r = await fetchAuth(`/scan/last?${scanQuery(paper, dpi, opts)}`, { method: 'POST' });
  if (!r.ok) {
    const body = await r.text();
    if (scanResponseCanceled(body, r.status)) {
      toast(scanResponse(body, r.status));
      return null;
    }
    throw new Error(scanResponse(body, r.status));
  }
  const js = await r.json();
  return js.id as string;
}

let streamAbort: AbortController | null = null;

// 600 dpi: the JPEG comes straight to this page
export async function startStream(paper: ScanPaper, dpi: number, opts?: ScanOptions): Promise<StoredFile | null> {
  scanUi.error = '';
  streamAbort = new AbortController();
  scanUi.streaming = true;
  const parts: BlobPart[] = [];
  let got = 0;
  try {
    const r = await fetchAuth(`/scan/stream.jpg?${scanQuery(paper, dpi, opts)}`, {
      cache: 'no-store',
      signal: streamAbort.signal,
    });
    if (!r.ok) {
      const body = await r.text();
      if (scanResponseCanceled(body, r.status)) {
        toast(scanResponse(body, r.status));
        return null;
      }
      throw new Error(scanResponse(body, r.status));
    }
    const id = `stream-${Date.now().toString(36)}`;
    const rd = r.body!.getReader();
    let t = 0;
    for (;;) {
      const { done, value } = await rd.read();
      if (done) break;
      parts.push(value);
      got += value.length;
      scanUi.received = got;
      if (Date.now() - t > 1500) {
        t = Date.now();
        setPreview(parts, id);
      }
    }
    setPreview(parts, id);
    if (device.scan?.state === 'canceled') return null;
    const f = await addFile({ name: scanName(), blob: new Blob(parts, { type: 'image/jpeg' }), source: 'scan' });
    scanUi.lastFile = f;
    toast('扫描件已保存到本地文件', 'ok');
    return f;
  } catch (e) {
    if ((e as Error).name !== 'AbortError') scanUi.error = displayError(e, '无法接收完整扫描件');
    return null;
  } finally {
    scanUi.streaming = false;
    streamAbort = null;
  }
}

export async function cancelScan() {
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), 5000);
  try {
    const r = await fetchAuth('/scan/cancel', { method: 'POST', signal: controller.signal });
    if (!r.ok) throw new Error(scanResponse(await r.text(), r.status));
    if ((await r.json()).ok !== true) throw new Error('设备未确认收到取消请求');
  } finally {
    clearTimeout(timeout);
  }
}

export function scanProgress(st: ScanState | null): number {
  return st && st.height ? Math.min(1, st.lines / st.height) : 0;
}

export function sourceLabel(s: string): string {
  return s === 'button' ? '设备按键' : s === 'escl' ? '电脑（AirScan）' : '网页';
}
