import { buildPdf, type PdfPage } from './pdfwriter';
import { PAPERS, paperPixels, place } from './layout';
import { canvasBlob, whiteCanvas, type Source } from './source';
import type { PrintOptions, Progress } from './print';

const limit = 30 * 1024 * 1024;
export const cupsMaxSheets = 8;
const url = '/api/cups-print';
function tokenHeaders(): Record<string, string> {
  try {
    const token = localStorage.getItem('lanToken');
    if (token) return { 'X-Print-Token': token };
  } catch { /* Storage is optional. */ }
  return {};
}

export type ConversionOffer = {ready:boolean; ticket?:string; reason?:string; systemAvailable?:boolean; systemRemaining?:number};
export async function conversionOffer(signal: AbortSignal): Promise<ConversionOffer> {
  const r = await fetch(url, { signal, cache: 'no-store', headers: tokenHeaders() });
  if (!r.ok) return {ready:false};
  const data = await r.json();
  if (data.ready !== true) return {ready:false};
  if (data.ticket !== undefined && !/^[a-f0-9]{32}$/i.test(data.ticket)) throw new Error('转换凭据无效');
  return {ready:true,ticket:data.ticket,reason:data.reason,
    systemAvailable:data.systemAvailable === true,
    systemRemaining:Number.isInteger(data.systemRemaining) && data.systemRemaining > 0 ? Math.min(300,data.systemRemaining) : 0};
}

export async function setSystemPrint(ticket: string, on: boolean, signal: AbortSignal): Promise<ConversionOffer> {
  const r = await fetch(url, { method: 'POST', signal, cache: 'no-store', body: '',
    headers: { ...tokenHeaders(), 'X-OnePrint-Cups-Ticket': ticket, 'Content-Type': 'application/x-oneprint-system-' + (on ? 'on' : 'off') } });
  if (!r.ok) throw new Error('无法更新系统打印授权');
  const data = await r.json();
  if (data.ready !== true || data.ticket !== ticket || data.systemAvailable !== true ||
      !Number.isInteger(data.systemRemaining) || (on ? data.systemRemaining <= 0 : data.systemRemaining !== 0))
    throw new Error('系统打印授权已失效');
  return data;
}

export async function cupsAvailable(signal: AbortSignal): Promise<boolean> {
  return (await conversionOffer(signal)).ready;
}

// A 600 dpi A4 canvas alone would take ~133 MiB. Keep just one strip
// and its compressed result. Prefer lossless text even on a colour page.
async function encodeStrip(c: HTMLCanvasElement, gray: boolean, budget: number) {
  const {width, height} = c;
  const ctx = c.getContext('2d')!;
  let lossless: Uint8Array | undefined;
  if (typeof CompressionStream === 'function') {
    const rgba = ctx.getImageData(0, 0, width, height).data;
    let mono = gray;
    if (!gray) {
      mono = true;
      for (let i = 0; i < rgba.length; i += 4) {
        if (rgba[i] !== rgba[i+1] || rgba[i] !== rgba[i+2]) { mono = false; break; }
      }
    }
    const samples = new Uint8Array(width * height * (mono ? 1 : 3));
    for (let i = 0, j = 0; i < rgba.length; i += 4) {
      samples[j++] = rgba[i];
      if (!mono) {
        samples[j++] = rgba[i+1];
        samples[j++] = rgba[i+2];
      }
    }
    const stream = new Blob([samples]).stream().pipeThrough(new CompressionStream('deflate'));
    lossless = new Uint8Array(await new Response(stream).arrayBuffer());
    if (lossless.length <= budget) return { deflate: lossless, gray: mono };
    gray = mono;
  }
  // Photo-heavy strips and browsers without streaming compression.
  const jpeg = new Uint8Array(await (await canvasBlob(c, 'image/jpeg', 0.92)).arrayBuffer());
  if (lossless && lossless.length <= jpeg.length) return { deflate: lossless, gray };
  return { jpeg };
}

// Render only the selected pages, at the previewed scale. Do not send the
// original PDF (attachments, metadata, file name or hidden layers).
export async function renderCupsPdf(src: Source, o: PrintOptions, progress: Progress, signal: AbortSignal): Promise<Blob> {
  if (o.paper !== 'a4' || o.pages.length * o.copies > cupsMaxSheets) throw new Error('在线转换仅支持 A4，每次最多 8 页（含份数）。');
  const paper = PAPERS.a4;
  const k = o.dpi / 72;
  const { w, h } = paperPixels('a4', o.dpi);
  const rows = 512;
  const canvas = whiteCanvas(w, rows);
  const ctx = canvas.getContext('2d', {willReadFrequently:true})!;
  const tooLarge = () => new Error(o.dpi === 600 ? '在线转换超过 30 MiB，请改用 300 dpi 或减少页数。' : '在线转换超过 30 MiB，请减少页数或缩小图片。');
  let bytes = 0;
  const pages: PdfPage[] = [];
  src.pin?.();
  try {
    for (const page of o.pages) {
      signal.throwIfAborted();
      const ps = src.pages[page];
      const pl = place(ps.w, ps.h, 'a4', o.fit, o.orientation);
      const images: PdfPage['images'] = [];
      for (let top = 0; top < h; top += rows) {
        signal.throwIfAborted();
        const height = Math.min(rows, h - top);
        if (height !== canvas.height) canvas.height = height;
        ctx.fillStyle = '#fff';
        ctx.fillRect(0, 0, w, height);
        await src.draw(canvas, page, pl.rot, pl.scale * k, pl.x * k, pl.y * k - top, true);
        signal.throwIfAborted();
        if (o.gray) {
          ctx.globalCompositeOperation = 'saturation';
          ctx.fillStyle = '#000';
          ctx.fillRect(0, 0, w, height);
          ctx.globalCompositeOperation = 'source-over';
        }
        const encoded = await encodeStrip(canvas, o.gray, limit * height / h / o.pages.length);
        bytes += ('jpeg' in encoded ? encoded.jpeg! : encoded.deflate).length;
        if (bytes > limit) throw tooLarge();
        images.push({ ...encoded, px: w, py: height, x: 0, y: paper.h * top / h, w: paper.w, h: paper.h * height / h });
        progress(pages.length + (top + height) / h, o.pages.length);
      }
      pages.push({ w: paper.w, h: paper.h, images });
    }
  } finally {
    src.unpin?.();
    canvas.width = canvas.height = 1;
  }
  signal.throwIfAborted();
  const pdf = buildPdf(Array.from({ length: o.copies }, () => pages).flat());
  if (pdf.size > limit) throw tooLarge();
  return pdf;
}

const errors: Record<string, string> = {
  denied: '此设备没有打印权限。',
  no_reviewed_driver: '当前打印机没有可用的在线驱动，或连接已发生变化。',
  converter_busy: '转换服务正在处理其他作业，请稍后再试。',
  invalid_pdf: '在线转换文件无效或超过 30 MiB。',
  usb_busy: '设备正在扫描或打印，请稍后再试。',
  usb_unconfirmed: '无法确认 USB 发送结果，请先检查打印机是否出纸，避免重复打印。',
  cloud_unavailable: '在线转换暂不可用。',
  conversion_failed: '后台转换未完成，请稍后再试。',
};

export async function sendCupsPdf(pdf: Blob, signal: AbortSignal, ticket?: string): Promise<void> {
  const r = await fetch(url, { method: 'POST', headers: { ...tokenHeaders(), ...(ticket ? {'X-OnePrint-Cups-Ticket':ticket} : {}), 'Content-Type': 'application/x-oneprint-cups-pdf' },
    body: pdf, signal, cache: 'no-store' });
  const result = await r.json().catch(() => ({}));
  if (!r.ok || result.sent !== true) throw new Error(errors[result.error] || '作业结果未确认，请先检查是否出纸。');
}
