// Reference-counted LRU cache for open document sources. Evicted entries stay
// open while any async draw or viewer/print session still holds a lease.

export interface CacheResource {
  close(): void;
}

interface Entry<T extends CacheResource> {
  promise: Promise<T>;
  raw: T | null;
  refs: number;
  evicted: boolean;
  closed: boolean;
}

export class RefCountCache<T extends CacheResource> {
  private readonly map = new Map<string, Entry<T>>();
  private readonly max: number;

  constructor(max = 12) {
    this.max = Math.max(1, max);
  }

  get size(): number {
    return this.map.size;
  }

  private maybeClose(entry: Entry<T>): void {
    if (!entry.closed && entry.evicted && entry.refs === 0 && entry.raw) {
      entry.closed = true;
      try {
        entry.raw.close();
      } catch {
        // ignore double-close or browser teardown errors
      }
    }
  }

  get(
    key: string,
    open: () => Promise<T>,
    wrap: (raw: T, hold: () => () => void) => T,
  ): Promise<T> {
    const existing = this.map.get(key);
    if (existing) {
      this.map.delete(key);
      this.map.set(key, existing);
      return existing.promise;
    }

    const entry: Entry<T> = {
      promise: null as unknown as Promise<T>,
      raw: null,
      refs: 0,
      evicted: false,
      closed: false,
    };

    const hold = (): (() => void) => {
      entry.refs++;
      let released = false;
      return () => {
        if (released) return;
        released = true;
        if (entry.refs > 0) entry.refs--;
        this.maybeClose(entry);
      };
    };

    entry.promise = open().then(
      (raw) => {
        entry.raw = raw;
        if (entry.evicted && entry.refs === 0) {
          this.maybeClose(entry);
        }
        return wrap(raw, hold);
      },
      (err) => {
        if (this.map.get(key) === entry) this.map.delete(key);
        entry.evicted = true;
        throw err;
      },
    );

    // Prevent unhandled rejection if caller evicted before catching
    entry.promise.catch(() => {});
    this.map.set(key, entry);

    while (this.map.size > this.max) {
      const oldestKey = this.map.keys().next().value;
      if (oldestKey === undefined) break;
      const oldest = this.map.get(oldestKey)!;
      this.map.delete(oldestKey);
      oldest.evicted = true;
      this.maybeClose(oldest);
    }

    return entry.promise;
  }

  forget(key: string): void {
    const entry = this.map.get(key);
    if (!entry) return;
    this.map.delete(key);
    entry.evicted = true;
    this.maybeClose(entry);
  }

  clear(): void {
    for (const [key, entry] of this.map) {
      this.map.delete(key);
      entry.evicted = true;
      this.maybeClose(entry);
    }
  }
}
