// The Files tab's store: images and PDFs kept in IndexedDB (this browser
// only), with thumbnails.

import { displayError } from './zh';
import * as db from './db';
import type { StoredFile } from './db';
import { imageDpi } from './imageinfo';
import { canvasBlob, cachedSource, forgetSource, isPdf, openSource, renderThumb, type Source } from './source';

export type { StoredFile };

// the list is replaced, never mutated: plain objects, as IndexedDB stores them
class Files {
  list = $state.raw<StoredFile[]>([]);
  loaded = $state(false);
  error = $state('');
}
export const files = new Files();

const THUMB = 360;

// other tabs of this browser share the store: tell them when it changes
const channel = typeof BroadcastChannel === 'function' ? new BroadcastChannel('printer-web-files') : null;
if (channel) channel.onmessage = () => loadFiles();
function changed() {
  channel?.postMessage('changed');
}

export async function loadFiles() {
  try {
    const all = await db.allFiles();
    all.sort((a, b) => b.created - a.created);
    files.list = all;
    files.error = '';
  } catch (e) {
    files.error = `无法打开本地文件库：${displayError(e, '请检查浏览器存储权限')}`;
  }
  files.loaded = true;
}

function fileType(type: string, name: string): string {
  if (isPdf(type, name)) return 'application/pdf';
  if (type.startsWith('image/')) return type;
  // File pickers do not always give a MIME type (notably for HEIC photos).
  if (type && type !== 'application/octet-stream') return '';
  const ext = /\.(jpe?g|png|gif|webp|avif|bmp|tiff?|heic|heif)$/i.exec(name)?.[1].toLowerCase();
  if (!ext) return '';
  return `image/${ext === 'jpg' ? 'jpeg' : ext === 'tif' ? 'tiff' : ext}`;
}

export function isSupported(type: string, name: string): boolean {
  return !!fileType(type, name);
}

export interface NewFile {
  id?: string;
  name: string;
  blob: Blob;
  source: StoredFile['source'];
  scanId?: string;
}

// Decode before persistence so valid files are usable even without IndexedDB.
export async function prepareFile(n: NewFile): Promise<StoredFile> {
  const type = fileType(n.blob.type, n.name);
  if (!type) throw new Error('请选择 PDF 或图片');
  // Preserve the bytes, but supply the inferred type to the image decoder.
  const blob = n.blob.type === type ? n.blob : n.blob.slice(0, n.blob.size, type);
  const dpi = type === 'application/pdf' ? null : imageDpi(await blob.slice(0, 65536).arrayBuffer());
  const src = await openSource(blob, type, dpi);
  try {
    // A thumbnail is optional, including when browser canvas limits prevent encoding it.
    const thumb = await renderThumb(src, 0, THUMB)
      .then((canvas) => canvasBlob(canvas, 'image/jpeg', 0.8))
      .catch(() => undefined);
    const first = src.pages[0];
    return {
      id: n.id || db.newId(n.source === 'scan' ? 'scan' : 'f'),
      name: n.name,
      type,
      size: n.blob.size,
      created: Date.now(),
      source: n.source,
      blob,
      thumb,
      pages: src.pages.length,
      width: src.kind === 'image' ? Math.round((first.w * (dpi || 72)) / 72) : Math.round(first.w),
      height: src.kind === 'image' ? Math.round((first.h * (dpi || 72)) / 72) : Math.round(first.h),
      dpi,
      scanId: n.scanId,
    };
  } finally {
    src.close();
  }
}

export async function saveFile(f: StoredFile): Promise<void> {
  await db.addFile(f);
  files.list = [f, ...files.list.filter((x) => x.id !== f.id)];
  changed();
}

export async function addFile(n: NewFile): Promise<StoredFile> {
  const f = await prepareFile(n);
  await saveFile(f);
  return f;
}

export async function removeFile(id: string) {
  await db.deleteFile(id);
  files.list = files.list.filter((f) => f.id !== id);
  const u = thumbs.get(id);
  if (u) URL.revokeObjectURL(u);
  thumbs.delete(id);
  forgetSource(id);
  changed();
}

export async function renameFile(id: string, name: string) {
  const f = files.list.find((x) => x.id === id);
  if (!f || !name.trim()) return;
  const g = { ...f, name: name.trim() };
  await db.putFile(g);
  files.list = files.list.map((x) => (x.id === id ? g : x));
  changed();
}

// A file another tab stored: into this tab's list.
export async function storedFile(id: string): Promise<StoredFile | null> {
  const f = (await db.getFile(id)) ?? null;
  if (f && !files.list.some((x) => x.id === id)) files.list = [f, ...files.list];
  return f;
}

export function findFile(id: string): StoredFile | undefined {
  return files.list.find((f) => f.id === id);
}

const thumbs = new Map<string, string>();

export function thumbUrl(f: StoredFile): string {
  let u = thumbs.get(f.id);
  if (!u && f.thumb) {
    u = URL.createObjectURL(f.thumb);
    thumbs.set(f.id, u);
  }
  return u || '';
}

export function fileSource(f: StoredFile): Promise<Source> {
  return cachedSource(f.id, () => openSource(f.blob, f.type, f.dpi ?? null));
}

export function download(blob: Blob, name: string) {
  const u = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = u;
  a.download = name;
  document.body.appendChild(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(u), 30000);
}

export function formatSize(n: number): string {
  if (n < 1024) return `${n} B`;
  if (n < 1048576) return `${Math.round(n / 1024)} KB`;
  return `${(n / 1048576).toFixed(1)} MB`;
}

export function stamp(d = new Date()): string {
  const z = (n: number) => String(n).padStart(2, '0');
  return `${d.getFullYear()}-${z(d.getMonth() + 1)}-${z(d.getDate())} ${z(d.getHours())}.${z(d.getMinutes())}.${z(d.getSeconds())}`;
}
