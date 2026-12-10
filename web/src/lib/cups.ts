import { buildPdf, type PdfPage } from './pdfwriter';
import { PAPERS, place } from './layout';
import { canvasBlob, whiteCanvas, type Source } from './source';
import type { PrintOptions, Progress } from './print';

const limit = 2 * 1024 * 1024;
export const cupsMaxSheets = 8;
const url = '/api/cups-print';
function tokenHeaders(): Record<string, string> {
  try {
    const token = localStorage.getItem('lanToken');
    if (token) return { 'X-Print-Token': token };
  } catch { /* Storage is optional. */ }
  return {};
}

export type CupsOffer = { reason: 'unmatched' | 'mismatch'; ticket?: string };

export function parseCupsOffer(value: unknown): CupsOffer | null {
  if (!value || typeof value !== 'object' || !('ready' in value) || value.ready !== true) return null;
  if (!('reason' in value) && !('ticket' in value)) return { reason: 'unmatched' }; // old firmware
  if (!('ticket' in value) || typeof value.ticket !== 'string' || !('reason' in value)) return null;
  if (!/^[a-f0-9]{32}$/.test(value.ticket) || (value.reason !== 'unmatched' && value.reason !== 'mismatch')) return null;
  return { reason: value.reason, ticket: value.ticket };
}

export async function fetchCupsOffer(signal: AbortSignal): Promise<CupsOffer | null> {
  const r = await fetch(url, { signal, cache: 'no-store', headers: tokenHeaders() });
  return r.ok ? parseCupsOffer(await r.json()) : null;
}

// Render only the selected pages, at the previewed scale. Do not send the
// original PDF (attachments, metadata, file name or hidden layers).
export async function renderCupsPdf(src: Source, o: PrintOptions, progress: Progress, signal: AbortSignal): Promise<Blob> {
  if (o.paper !== 'a4' || o.pages.length * o.copies > cupsMaxSheets) throw new Error('在线转换仅支持 A4，每次最多 8 页（含份数）。');
  const paper = PAPERS.a4;
  const k = 150 / 72;
  const canvas = whiteCanvas(paper.w * k, paper.h * k);
  const ctx = canvas.getContext('2d')!;
  const pages: PdfPage[] = [];
  src.pin?.();
  try {
    for (const page of o.pages) {
      signal.throwIfAborted();
      const ps = src.pages[page];
      const pl = place(ps.w, ps.h, 'a4', o.fit, o.orientation);
      ctx.fillStyle = '#fff';
      ctx.fillRect(0, 0, canvas.width, canvas.height);
      await src.draw(canvas, page, pl.rot, pl.scale * k, pl.x * k, pl.y * k, true);
      if (o.gray) {
        ctx.globalCompositeOperation = 'saturation';
        ctx.fillStyle = '#000';
        ctx.fillRect(0, 0, canvas.width, canvas.height);
        ctx.globalCompositeOperation = 'source-over';
      }
      const jpeg = new Uint8Array(await (await canvasBlob(canvas, 'image/jpeg', 0.82)).arrayBuffer());
      pages.push({ w: paper.w, h: paper.h, images: [{ jpeg, px: canvas.width, py: canvas.height, x: 0, y: 0, w: paper.w, h: paper.h }] });
      progress(pages.length, o.pages.length);
    }
  } finally {
    src.unpin?.();
    canvas.width = canvas.height = 1;
  }
  signal.throwIfAborted();
  const pdf = buildPdf(Array.from({ length: o.copies }, () => pages).flat());
  if (pdf.size > limit) throw new Error('在线转换文件超过 2 MB，请减少页数后再试。');
  return pdf;
}

const errors: Record<string, string> = {
  denied: '此设备没有打印权限。',
  no_reviewed_driver: '当前打印机没有可用的在线驱动，或连接已发生变化。',
  converter_busy: '转换服务正在处理其他作业，请稍后再试。',
  invalid_pdf: '在线转换文件无效或超过 2 MB。',
  usb_busy: '打印桥正在扫描或打印，请稍后再试。',
  usb_unconfirmed: '无法确认 USB 发送结果，请先检查打印机是否出纸，避免重复打印。',
  cloud_unavailable: '在线转换暂不可用。',
  conversion_failed: '后台转换未完成，请稍后再试。',
};

export async function sendCupsPdf(pdf: Blob, signal: AbortSignal, offer: CupsOffer): Promise<void> {
  const headers = { ...tokenHeaders(), 'Content-Type': 'application/x-oneprint-cups-pdf',
    ...(offer.ticket ? { 'X-OnePrint-CUPS-Ticket': offer.ticket } : {}) };
  const r = await fetch(url, { method: 'POST', headers,
    body: pdf, signal, cache: 'no-store' });
  const result = await r.json().catch(() => ({}));
  if (!r.ok || result.sent !== true) throw new Error(errors[result.error] || '作业结果未确认，请先检查是否出纸。');
}
