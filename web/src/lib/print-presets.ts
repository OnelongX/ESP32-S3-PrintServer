// Named print presets in the browser. The dialog already remembers the last
// paper, colour and quality; presets keep a named combination (including fit
// and orientation) so a household can switch between e.g. "作业" and "照片".

import type { Fit, Orientation, PaperId } from './layout';

export type Quality = 'auto' | 'fast' | 'standard' | 'hd';
export interface PrintPreset {
  quality?: Quality;
  name: string;
  paper: PaperId;
  fit: Fit;
  orientation: Orientation;
  gray: boolean;
  dpi: 300 | 600;
}

export interface PresetStorage {
  getItem(key: string): string | null;
  setItem(key: string, value: string): void;
}

export const MAX_PRESETS = 8;
export const MAX_NAME = 24;
export const PRESET_STORAGE_KEY = 'printPresets.v1';

const PAPERS: PaperId[] = ['a4', 'letter', 'a3', 'label100'];
const FITS: Fit[] = ['fit', 'fill', 'actual'];
const ORIENTATIONS: Orientation[] = ['auto', 'portrait', 'landscape'];

function defaultStorage(): PresetStorage | null {
  try {
    return typeof localStorage === 'undefined' ? null : localStorage;
  } catch {
    return null;
  }
}

export function sanitizeName(raw: string): string {
  return raw.replace(/\s+/g, ' ').trim().slice(0, MAX_NAME);
}

export function parsePresets(json: string | null): PrintPreset[] {
  if (!json) return [];
  let raw: unknown;
  try {
    raw = JSON.parse(json);
  } catch {
    return [];
  }
  if (!Array.isArray(raw)) return [];
  const out: PrintPreset[] = [];
  for (const item of raw) {
    if (!item || typeof item !== 'object') continue;
    const o = item as Record<string, unknown>;
    const name = typeof o.name === 'string' ? sanitizeName(o.name) : '';
    if (!name) continue;
    out.push({
      name,
      paper: PAPERS.includes(o.paper as PaperId) ? (o.paper as PaperId) : 'a4',
      fit: FITS.includes(o.fit as Fit) ? (o.fit as Fit) : 'fit',
      orientation: ORIENTATIONS.includes(o.orientation as Orientation)
        ? (o.orientation as Orientation)
        : 'auto',
      ...(['auto','fast','standard','hd'].includes(String(o.quality)) && typeof o.quality === 'string'
        ? {quality:o.quality as Quality} : {}),
      gray: o.gray === true,
      dpi: o.dpi === 300 ? 300 : 600,
    });
    if (out.length >= MAX_PRESETS) break;
  }
  return out;
}

// Replacing a name moves that preset to the front; the oldest is dropped.
export function upsertPreset(list: PrintPreset[], preset: PrintPreset): PrintPreset[] {
  const name = sanitizeName(preset.name);
  if (!name) return list;
  const clean = { ...preset, name };
  return [clean, ...list.filter((p) => p.name !== name)].slice(0, MAX_PRESETS);
}

export function removePreset(list: PrintPreset[], name: string): PrintPreset[] {
  return list.filter((p) => p.name !== name);
}

export function loadPresets(store: PresetStorage | null = defaultStorage()): PrintPreset[] {
  try {
    return parsePresets(store?.getItem(PRESET_STORAGE_KEY) ?? null);
  } catch {
    return [];
  }
}

export function storePresets(list: PrintPreset[], store: PresetStorage | null = defaultStorage()): void {
  try {
    store?.setItem(PRESET_STORAGE_KEY, JSON.stringify(list.slice(0, MAX_PRESETS)));
  } catch {
    /* private mode or quota */
  }
}
