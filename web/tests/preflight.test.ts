import { test } from 'node:test';
import assert from 'node:assert/strict';
import { analyzePdfFonts, decodePdfName, fontWarning } from '../src/lib/preflight.ts';

const bytes = (s: string) => new TextEncoder().encode(s);

test('a font without an embedded file is reported', () => {
  const report = analyzePdfFonts(bytes(
    '3 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /SimSun >>\nendobj\n',
  ));
  assert.equal(report.text, true);
  assert.equal(report.missing, 1);
  assert.equal(report.cjk, true);
  assert.equal(report.fonts[0].name, 'SimSun');
  assert.match(fontWarning(report), /中文相关字体/);
});

test('a font with a FontFile descriptor counts as embedded', () => {
  const report = analyzePdfFonts(bytes([
    '3 0 obj\n<< /Type /Font /Subtype /TrueType /BaseFont /SimSun /FontDescriptor 5 0 R >>\nendobj\n',
    '5 0 obj\n<< /Type /FontDescriptor /FontFile2 6 0 R >>\nendobj\n',
    '6 0 obj\n<< /Length 4 >>\nstream\nxxxx\nendstream\nendobj\n',
  ].join('')));
  assert.equal(report.missing, 0);
  assert.equal(report.embedded, 1);
  assert.equal(report.cjk, false);
  assert.equal(fontWarning(report), '');
});

test('a Type0 font looks through DescendantFonts for its descriptor', () => {
  const report = analyzePdfFonts(bytes([
    '3 0 obj\n<< /Type /Font /Subtype /Type0 /BaseFont /STSong /DescendantFonts [7 0 R] >>\nendobj\n',
    '7 0 obj\n<< /Type /Font /Subtype /CIDFontType2 /FontDescriptor 8 0 R >>\nendobj\n',
    '8 0 obj\n<< /Type /FontDescriptor /FontFile3 9 0 R >>\nendobj\n',
  ].join('')));
  assert.equal(report.missing, 0);
  assert.equal(report.embedded, 1);
});

test('a PDF without fonts has nothing to warn about', () => {
  const report = analyzePdfFonts(bytes('%PDF-1.7\n1 0 obj\n<< /Type /Catalog >>\nendobj\n'));
  assert.equal(report.text, false);
  assert.equal(report.missing, 0);
  assert.equal(fontWarning(report), '');
  assert.equal(fontWarning(null), '');
});

test('fonts hidden in an object stream fall back to the document-wide check', () => {
  const missing = analyzePdfFonts(bytes('%PDF-1.7\n<< /BaseFont /SimSun >>\n'));
  assert.equal(missing.missing, 1);
  assert.equal(missing.cjk, true);

  const embedded = analyzePdfFonts(bytes('%PDF-1.7\n<< /BaseFont /SimSun >>\n<< /FontFile2 4 0 R >>\n'));
  assert.equal(embedded.missing, 0);
  assert.equal(fontWarning(embedded), '');
});

test('a non-CJK missing font gets a general warning', () => {
  const report = analyzePdfFonts(bytes('3 0 obj\n<< /Type /Font /BaseFont /Helvetica >>\nendobj\n'));
  assert.equal(report.cjk, false);
  assert.equal(report.missing, 1);
  assert.match(fontWarning(report), /字体未嵌入/);
  assert.doesNotMatch(fontWarning(report), /中文相关/);
});

test('PDF name escapes are decoded', () => {
  assert.equal(decodePdfName('SimSun#20Bold'), 'SimSun Bold');
  assert.equal(decodePdfName('A#23B'), 'A#B');
  assert.equal(decodePdfName('Plain'), 'Plain');
});
