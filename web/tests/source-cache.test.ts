import { test } from 'node:test';
import assert from 'node:assert/strict';
import { RefCountCache } from '../src/lib/source-cache.ts';

interface FakeDoc {
  id: string;
  closed: boolean;
  close(): void;
  drawAsync(delayMs: number): Promise<void>;
}

function makeDoc(id: string): FakeDoc {
  return {
    id,
    closed: false,
    close() {
      this.closed = true;
    },
    async drawAsync(delayMs: number) {
      if (this.closed) throw new Error(`${id}: closed before draw completed`);
      await new Promise((r) => setTimeout(r, delayMs));
      if (this.closed) throw new Error(`${id}: closed during active draw`);
    },
  };
}

test('evicted sources wait for active draws and pins before closing', async () => {
  const cache = new RefCountCache<FakeDoc>(3);
  const rawDocs: FakeDoc[] = [];

  const get = (id: string) =>
    cache.get(
      id,
      async () => {
        const d = makeDoc(id);
        rawDocs.push(d);
        return d;
      },
      (raw, hold) => ({
        id: raw.id,
        get closed() {
          return raw.closed;
        },
        close() {
          // cache manages lifecycle
        },
        async drawAsync(delayMs: number) {
          const release = hold();
          try {
            await raw.drawAsync(delayMs);
          } finally {
            release();
          }
        },
      }),
    );

  const d1 = await get('doc-1');
  const d2 = await get('doc-2');
  const p1 = d1.drawAsync(25);
  const p2 = d2.drawAsync(25);

  // Evict doc-1 and doc-2 while their async draws are still running
  await get('doc-3');
  await get('doc-4');
  await get('doc-5');

  assert.equal(rawDocs[0].closed, false, 'evicted doc-1 stays open while draw is active');
  assert.equal(rawDocs[1].closed, false, 'evicted doc-2 stays open while draw is active');

  await Promise.all([p1, p2]);
  assert.equal(rawDocs[0].closed, true, 'evicted doc-1 closes once its active draw finishes');
  assert.equal(rawDocs[1].closed, true, 'evicted doc-2 closes once its active draw finishes');
  assert.equal(rawDocs[2].closed, false, 'doc-3 remains warm in the 3-slot cache');

  cache.forget('doc-3');
  assert.equal(rawDocs[2].closed, true, 'unheld doc-3 closes immediately on forget');
});
