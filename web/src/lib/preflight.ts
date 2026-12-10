// Print preflight for PDFs. The browser renders each page itself, so a PDF
// whose fonts are not embedded falls back to a local font: Chinese text can
// then print as blanks or the wrong glyphs, with no error anywhere. This is a
// byte-level check (no PDF parser): it reports the declared base fonts and
// whether a FontFile is present. A missing font is a warning, never a block.

export interface PdfFont {
  name: string;
  embedded: boolean;
}

export interface FontReport {
  fonts: PdfFont[];
  embedded: number;
  missing: number;
  cjk: boolean; // a missing font looks like a CJK family
  text: boolean; // the PDF declares fonts at all
}

const CJK = /(simsun|simhei|fangsong|kaiti|stsong|stheiti|stkaiti|songti|heiti|yahei|宋体|黑体|仿宋|楷体|微软雅黑)/i;
const FONT_FILE = /\/FontFile[23]?\b/;
const FONT_OBJECT = /\/(?:Type\s*\/Font|Subtype\s*\/(?:Type0|Type1|TrueType|CIDFontType0|CIDFontType2))\b/;
const BASE_FONT = /\/BaseFont\s*\/([^\s/[\]<>()]+)/;

function latin1(bytes: Uint8Array): string {
  const parts: string[] = [];
  for (let i = 0; i < bytes.length; i += 0x8000) {
    parts.push(String.fromCharCode(...bytes.subarray(i, i + 0x8000)));
  }
  return parts.join('');
}

// PDF names escape space and punctuation as #xx.
export function decodePdfName(raw: string): string {
  return raw.replace(/#([0-9a-fA-F]{2})/g, (_, hex: string) => String.fromCharCode(parseInt(hex, 16)));
}

function descriptorEmbedded(objects: Map<number, string>, ref: number): boolean {
  const body = objects.get(ref);
  return !!body && FONT_FILE.test(body);
}

function isEmbedded(body: string, objects: Map<number, string>): boolean {
  if (FONT_FILE.test(body)) return true;
  const desc = /\/FontDescriptor\s+(\d+)\s+\d+\s+R/.exec(body);
  if (desc && descriptorEmbedded(objects, Number(desc[1]))) return true;
  const kids = /\/DescendantFonts\s*\[\s*(\d+)\s+\d+\s+R/.exec(body);
  if (kids) {
    const cid = objects.get(Number(kids[1]));
    const cd = cid && /\/FontDescriptor\s+(\d+)\s+\d+\s+R/.exec(cid);
    if (cd && descriptorEmbedded(objects, Number(cd[1]))) return true;
  }
  return false;
}

export function analyzePdfFonts(bytes: Uint8Array): FontReport {
  const text = latin1(bytes);
  const objects = new Map<number, string>();
  const objectRe = /(\d+)\s+\d+\s+obj\b([\s\S]*?)endobj/g;
  let match: RegExpExecArray | null;
  while ((match = objectRe.exec(text))) objects.set(Number(match[1]), match[2]);

  const fonts: PdfFont[] = [];
  const seen = new Set<string>();
  const add = (raw: string, embedded: boolean) => {
    const name = decodePdfName(raw);
    if (!name || seen.has(name)) return;
    seen.add(name);
    fonts.push({ name, embedded });
  };

  for (const body of objects.values()) {
    if (!FONT_OBJECT.test(body)) continue;
    const base = BASE_FONT.exec(body);
    if (!base) continue;
    add(base[1], isEmbedded(body, objects));
  }

  // Fonts in compressed object streams are not visible above. Use the declared
  // names and the document-wide FontFile presence; a fully embedded file is
  // the common case and must not raise a false alarm.
  if (!fonts.length) {
    const anyFile = FONT_FILE.test(text);
    const baseRe = /\/BaseFont\s*\/([^\s/[\]<>()]+)/g;
    while ((match = baseRe.exec(text))) add(match[1], anyFile);
  }

  const embedded = fonts.filter((f) => f.embedded).length;
  const missing = fonts.length - embedded;
  return {
    fonts,
    embedded,
    missing,
    cjk: fonts.some((f) => !f.embedded && CJK.test(f.name)),
    text: fonts.length > 0,
  };
}

export function fontWarning(report: FontReport | null): string {
  if (!report || !report.text || report.missing === 0) return '';
  if (report.cjk) {
    return `检测到 ${report.missing} 个中文相关字体未嵌入本文件，浏览器只能用本机字体替代；打印可能缺字或乱码，建议先用「打印到 PDF」重新生成或换用嵌入字体的版本。`;
  }
  return `检测到 ${report.missing} 个字体未嵌入本文件，浏览器会用本机字体替代，个别字符可能打印异常。`;
}
