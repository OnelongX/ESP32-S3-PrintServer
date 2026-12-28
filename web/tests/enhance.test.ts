import { test } from 'node:test';
import assert from 'node:assert/strict';
import { enhanceDocument } from '../src/lib/autocrop.ts';

test('enhanceDocument whitens light-grey paper while preserving dark text and red stamp', () => {
  const w = 40;
  const h = 40;
  const px = new Uint8ClampedArray(w * h * 4);
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const i = (y * w + x) * 4;
      // light grey paper background
      let r = 216,
        g = 218,
        b = 214;
      if (y >= 8 && y < 14 && x >= 6 && x < 24) {
        // dark grey scanned text
        r = 35;
        g = 36;
        b = 38;
      } else if (y >= 22 && y < 30 && x >= 18 && x < 30) {
        // red stamp
        r = 185;
        g = 40;
        b = 42;
      }
      px[i] = r;
      px[i + 1] = g;
      px[i + 2] = b;
      px[i + 3] = 255;
    }
  }

  enhanceDocument(px, w, h);

  // Paper border becomes pure white
  assert.deepEqual([px[0], px[1], px[2], px[3]], [255, 255, 255, 255]);
  // Dark text becomes deep black
  const textIdx = (10 * w + 10) * 4;
  assert.ok(px[textIdx] < 16 && px[textIdx + 1] < 16 && px[textIdx + 2] < 16);
  // Red stamp stays distinctly red rather than greyed out
  const stampIdx = (25 * w + 22) * 4;
  assert.ok(px[stampIdx] > px[stampIdx + 1] * 2.5 && px[stampIdx] > px[stampIdx + 2] * 2.5);
});
