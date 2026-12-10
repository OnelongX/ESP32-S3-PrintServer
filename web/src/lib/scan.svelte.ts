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
}

function scanQuery(paper: ScanPaper, dpi: number, opts?: ScanOptions): string {
  const q = new URLSearchParams({ paper, dpi: String(dpi) });
  if (opts?.gray) q.set('gray', '1');
  if (opts?.clean) q.set('clean', '1');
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
    const entered = window.prompt('此打印桥已启用局域网访问口令，请输入口令：');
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
  lastFile = $state.raw<StoredFile | null>(null); // the newest scan saved here
}
export const scanUi = new ScanUi();

const POLL_MS = 1200;

let following = ''; // the kept scan this page reads
const waiters = new Map<string, ((f: StoredFile | null) => void)[]>();

// Resolves with the file once the scan `id` is in Files (null if it failed).
export function whenSaved(id: string): Promise<StoredFile | null> {
  // Start reading the kept image immediately. Do not depend on a later
  // /api/state or /events update: those connections can be reset while the
  // scanner is running, and the scan itself would still finish.
  void follow(id);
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

// Reads a kept scan as it grows, then saves it.
async function follow(id: string) {
  if (following === id) return;
  following = id;
  scanUi.error = '';
  const parts: BlobPart[] = [];
  let from = 0;
  let state = 'scanning';
  let shown = 0;
  try {
    let failures = 0;
    for (;;) {
      let r: Response;
      try {
        r = await fetch(`/scan/last.jpg?id=${encodeURIComponent(id)}&from=${from}`, { cache: 'no-store' });
      } catch (e) {
        // The S3 closes idle web connections and is short of connection-task
        // memory while the scanner is active. A transient reset is not a
        // failed scan; keep reading the growing kept image.
        if (++failures > 20) throw e;
        await new Promise((res) => setTimeout(res, 500));
        continue;
      }
      if (r.status === 404) {
        state = 'gone';
        break;
      }
      if (!r.ok) {
        if (r.status >= 500 && ++failures <= 20) {
          await new Promise((res) => setTimeout(res, 500));
          continue;
        }
        throw new Error(`读取扫描件失败（HTTP ${r.status}）`);
      }
      failures = 0;
      state = r.headers.get('X-Scan-State') || 'done';
      const b = new Uint8Array(await r.arrayBuffer());
      if (b.length) {
        parts.push(b);
        from += b.length;
        scanUi.received = from;
      }
      if (from && from !== shown) {
        setPreview(parts, id);
        shown = from;
      }
      if (state !== 'scanning') break;
      await new Promise((res) => setTimeout(res, POLL_MS));
      if (following !== id) return;
    }
    if (state === 'done' && from) {
      const { file, fresh } = await save(id, new Blob(parts, { type: 'image/jpeg' }));
      if (fresh) toast('扫描件已保存到本地文件', 'ok');
      settle(id, file);
    } else {
      settle(id, null);
    }
  } catch (e) {
    scanUi.error = `无法接收扫描件：${displayError(e, '请检查设备连接')}`;
    settle(id, null);
  } finally {
    if (following === id) following = '';
  }
}

async function check(st: ScanState | null) {
  if (!st || st.state === 'waiting') return;
  if (st.mode === 'last' && st.id && (st.state === 'scanning' || (st.state === 'done' && st.last_id === st.id))) {
    if (st.state === 'scanning') {
      void follow(st.id);
    } else if (st.recent) {
      try {
        if (!(await imported()).includes(st.id)) void follow(st.id);
      } catch (e) {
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
    if ((await r.json()).ok !== true) throw new Error('打印桥未确认收到取消请求');
  } finally {
    clearTimeout(timeout);
  }
}

export function scanProgress(st: ScanState | null): number {
  return st && st.height ? Math.min(1, st.lines / st.height) : 0;
}

export function sourceLabel(s: string): string {
  return s === 'button' ? '打印桥按键' : s === 'escl' ? '电脑（AirScan）' : '网页';
}
