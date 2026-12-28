// Documents to draw: PDF pages (pdf.js, loaded on first use) and images.
// Content units are points; an image of unknown resolution gets a nominal
// one that makes it A4-sized (`known: false`).

import type { PDFDocumentProxy } from 'pdfjs-dist/legacy/build/pdf.mjs';
import { contentMatrix, PAPERS, type Rotation } from './layout';
import { RefCountCache } from './source-cache';

type PdfJs = typeof import('pdfjs-dist/legacy/build/pdf.mjs');
let lib: Promise<PdfJs> | null = null;

export function pdfjs(): Promise<PdfJs> {
  const url = '/pdf.mjs';
  lib ||= import(/* @vite-ignore */ url).then((m: PdfJs) => {
    m.GlobalWorkerOptions.workerSrc = '/worker.mjs';
    return m;
  });
  return lib;
}

export interface PageSize {
  w: number; // points, after the page's own rotation
  h: number;
  known: boolean; // real physical size (PDF, or an image with a dpi)
}

export interface Source {
  kind: 'pdf' | 'image';
  pages: PageSize[];
  dpi: number | null; // images
  // Draws a page rotated by rot, s pixels per point, its rotated top left at
  // (tx, ty) canvas pixels. PDF pages repaint the whole canvas white first.
  draw(canvas: HTMLCanvasElement, page: number, rot: Rotation, s: number, tx: number, ty: number, print?: boolean, stretchX?: number): Promise<void>;
  pin?(): void;
  unpin?(): void;
  close(): void;
}

export function isPdf(type: string, name = ''): boolean {
  return type === 'application/pdf' || /\.pdf$/i.test(name);
}

export async function openSource(blob: Blob, type: string, dpi: number | null = null): Promise<Source> {
  return isPdf(type) ? openPdf(blob) : openImage(blob, dpi);
}

async function openPdf(blob: Blob): Promise<Source> {
  const m = await pdfjs();
  const data = new Uint8Array(await blob.arrayBuffer());
  const params = { data, isEvalSupported: false, useSystemFonts: true };
  const task = m.getDocument(params);
  let doc: PDFDocumentProxy;
  try {
    doc = await task.promise;
  } catch (e) {
    const name = (e as { name?: string }).name;
    throw new Error(name === 'PasswordException' ? '此 PDF 有密码保护' : '无法读取此 PDF');
  }
  const pages: PageSize[] = [];
  for (let i = 1; i <= doc.numPages; i++) {
    const p = await doc.getPage(i);
    const v = p.getViewport({ scale: 1 });
    pages.push({ w: v.width, h: v.height, known: true });
  }
  return {
    kind: 'pdf',
    pages,
    dpi: null,
    async draw(canvas, page, rot, s, tx, ty, print = false, stretchX = 1) {
      const p = await doc.getPage(page + 1);
      const viewport = p.getViewport({ scale: s, rotation: (p.rotate + rot) % 360 });
      await p.render({
        canvas,
        canvasContext: canvas.getContext('2d')!,
        viewport,
        transform: [stretchX, 0, 0, 1, tx, ty],
        intent: print ? 'print' : 'display',
        background: '#ffffff',
      }).promise;
    },
    close() {
      task.destroy();
    },
  };
}

interface DecodedImage {
  image: ImageBitmap | HTMLImageElement;
  w: number;
  h: number;
  close(): void;
}

async function decodeImage(blob: Blob): Promise<DecodedImage> {
  // Some browsers can render a local photo in <img> but reject the same
  // file in createImageBitmap (or do not expose that API).
  if (typeof createImageBitmap === 'function') {
    try {
      const bitmap = await createImageBitmap(blob, { imageOrientation: 'from-image' });
      return { image: bitmap, w: bitmap.width, h: bitmap.height, close: () => bitmap.close() };
    } catch {
      // Let the browser's ordinary image decoder try before reporting a failure.
    }
  }
  const url = URL.createObjectURL(blob);
  const img = new Image();
  try {
    await new Promise<void>((resolve, reject) => {
      img.onload = () => resolve();
      img.onerror = () => reject(new Error('image decoding failed'));
      img.src = url;
    });
    if (!img.naturalWidth || !img.naturalHeight) throw new Error('empty image');
    return {
      image: img, w: img.naturalWidth, h: img.naturalHeight,
      close() { img.removeAttribute('src'); URL.revokeObjectURL(url); },
    };
  } catch {
    URL.revokeObjectURL(url);
    if (/^image\/hei[cf](?:-sequence)?$/i.test(blob.type)) {
      throw new Error('此浏览器无法读取这张 HEIC/HEIF 照片，请转换为 JPG 或 PNG 后重试');
    }
    throw new Error('此浏览器无法读取该图片，请确认文件未损坏，或另存为 JPG、PNG 后重试');
  } finally {
    img.onload = img.onerror = null;
  }
}

async function openImage(blob: Blob, dpi: number | null): Promise<Source> {
  const decoded = await decodeImage(blob);
  const nominal = Math.max(decoded.w, decoded.h) / PAPERS.a4.hIn; // fills A4
  const ptPerPx = 72 / (dpi || nominal);
  const size = { w: decoded.w * ptPerPx, h: decoded.h * ptPerPx, known: !!dpi };
  return {
    kind: 'image',
    pages: [size],
    dpi,
    async draw(canvas, _page, rot, s, tx, ty, _print, stretchX = 1) {
      const ctx = canvas.getContext('2d')!;
      ctx.save();
      ctx.setTransform(stretchX, 0, 0, 1, 0, 0);
      ctx.transform(...contentMatrix(rot, size.w, size.h, { scale: s, x: tx, y: ty }, 1));
      ctx.scale(ptPerPx, ptPerPx);
      ctx.imageSmoothingEnabled = true;
      ctx.imageSmoothingQuality = 'high';
      ctx.drawImage(decoded.image, 0, 0);
      ctx.restore();
    },
    close() {
      decoded.close();
    },
  };
}

// A few open documents, by key (file id): reopening a big PDF is slow.
// Evicted entries stay open while any draw() or pin() lease is active.
const cache = new RefCountCache<Source>(12);

export function cachedSource(key: string, open: () => Promise<Source>): Promise<Source> {
  return cache.get(key, open, (raw, hold) => {
    const releases: (() => void)[] = [];
    return {
      kind: raw.kind,
      pages: raw.pages,
      dpi: raw.dpi,
      async draw(canvas, page, rot, s, tx, ty, print, stretchX) {
        const release = hold();
        try {
          await raw.draw(canvas, page, rot, s, tx, ty, print, stretchX);
        } finally {
          release();
        }
      },
      pin() {
        releases.push(hold());
      },
      unpin() {
        releases.pop()?.();
      },
      close() {
        // Cache manages the underlying handle once unpinned and idle.
      },
    };
  });
}

export function forgetSource(key: string) {
  cache.forget(key);
}

export async function withSource<T>(p: Promise<Source>, fn: (src: Source) => Promise<T>): Promise<T> {
  const src = await p;
  src.pin?.();
  try {
    return await fn(src);
  } finally {
    src.unpin?.();
  }
}

export function newCanvas(w: number, h: number): HTMLCanvasElement {
  const c = document.createElement('canvas');
  c.width = Math.max(1, Math.round(w));
  c.height = Math.max(1, Math.round(h));
  return c;
}

export function whiteCanvas(w: number, h: number): HTMLCanvasElement {
  const c = newCanvas(w, h);
  const ctx = c.getContext('2d', { willReadFrequently: true })!;
  ctx.fillStyle = '#fff';
  ctx.fillRect(0, 0, c.width, c.height);
  return c;
}

// A page, rotated, at s px per point (whole, on its own canvas).
export async function renderPage(src: Source, page: number, rot: Rotation, s: number): Promise<HTMLCanvasElement> {
  const ps = src.pages[page];
  const [w, h] = rot % 180 ? [ps.h, ps.w] : [ps.w, ps.h];
  const c = whiteCanvas(w * s, h * s);
  await src.draw(c, page, rot, s, 0, 0);
  return c;
}

// Fits a page in max x max pixels.
export async function renderThumb(src: Source, page: number, max: number, rot: Rotation = 0): Promise<HTMLCanvasElement> {
  const ps = src.pages[page];
  const [w, h] = rot % 180 ? [ps.h, ps.w] : [ps.w, ps.h];
  return renderPage(src, page, rot, Math.min(max / w, max / h));
}

export function canvasBlob(c: HTMLCanvasElement, type = 'image/jpeg', quality = 0.85): Promise<Blob> {
  return new Promise((resolve, reject) =>
    c.toBlob((b) => (b ? resolve(b) : reject(new Error('无法编码图片'))), type, quality),
  );
}
