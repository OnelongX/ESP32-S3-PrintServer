import { supplyName } from './zh';
import { parseUsbIpStatus, type UsbIpStatus } from './usbip';

// Live device state: the JSON snapshot the server pushes on GET /events
// (components/airprint/events.c) whenever something changes.

export interface Supply {
  name: string;
  color: string;
  level: number; // 0..100, < 0 unknown
}

export interface Job {
  id: number;
  queue?: number;
  name: string;
  user: string;
  state: 'pending' | 'held' | 'processing' | 'canceled' | 'aborted' | 'completed';
  reason: string;
  pages: number;
  bytes: number;
  time: number; // when it was created or ended, s since 1970 (device clock)
}

export interface PrinterState {
  name: string;
  model: string;
  connected: boolean;
  state: 'idle' | 'processing' | 'stopped';
  message: string;
  reasons: string[];
  supplies: Supply[];
  active: number;
  jobs: Job[];
}

export interface ScanState {
  scanner: boolean;
  hpEscl?: boolean;
  phase?: string;
  usb_ep?: number;
  reconnect_usb?: boolean;
  gray?: boolean;
  clean?: boolean;
  state: 'idle' | 'waiting' | 'scanning' | 'done' | 'failed' | 'canceled';
  mode: 'stream' | 'last';
  id: string;
  source: string; // web, stream, button, escl
  dpi: number;
  paper: string;
  width: number;
  height: number;
  lines: number;
  bytes: number;
  elapsed: number;
  recent: boolean; // ended in the last 10 minutes
  error: string;
  last: number; // bytes of the kept scan, 0 = none
  last_id: string;
  last_paper: string;
  last_dpi: number;
  button: { dpi: number; paper: string };
}

export interface PrinterTargetState {
  mode: 'usb' | 'net';
  host: string;
  port: number;
  driver: string;
  probe: 'idle' | 'ok' | 'failed';
  error: string;
  usb_supported?: boolean;
}

export interface ScanTargetState {
  mode: 'usb' | 'net';
  host: string;
  port: number;
  root: string;
  probe: 'idle' | 'ok' | 'failed';
  model: string;
  error: string;
  usb_supported?: boolean;
}

export function hasUsbHost(d: {
  usbip?: UsbIpStatus | null;
  target?: PrinterTargetState | null;
  scan_target?: ScanTargetState | null;
}): boolean {
  return d.usbip?.supported !== false && d.target?.usb_supported !== false && d.scan_target?.usb_supported !== false;
}

export interface AccessControlState {
  enabled: boolean;
  count: number;
}

export interface BridgeNetworkState {
  mode: 'dhcp' | 'static';
  ipv4: string;
  hostname: string;
}

export const device = $state({
  online: false, // a snapshot is available via SSE or the HTTP fallback
  polling: false,
  reconnecting: false,
  loaded: false,
  printer: null as PrinterState | null,
  scan: null as ScanState | null,
  target: null as PrinterTargetState | null,
  scan_target: null as ScanTargetState | null,
  network: null as BridgeNetworkState | null,
  access: null as AccessControlState | null,
  usbip: null as UsbIpStatus | null,
});

type Listener = (prev: {
  printer: PrinterState | null;
  scan: ScanState | null;
  target: PrinterTargetState | null;
  scan_target: ScanTargetState | null;
}) => void;
const listeners: Listener[] = [];

// called after every snapshot with the previous one
export function onState(fn: Listener): () => void {
  listeners.push(fn);
  return () => {
    const index = listeners.indexOf(fn);
    if (index >= 0) listeners.splice(index, 1);
  };
}

function apply(js: {
  printer?: PrinterState;
  scan?: ScanState;
  target?: PrinterTargetState;
  scan_target?: ScanTargetState;
  network?: BridgeNetworkState;
  access?: AccessControlState;
  usbip?: unknown;
}) {
  const prev = { printer: device.printer, scan: device.scan, target: device.target, scan_target: device.scan_target };
  device.printer = js.printer ?? null;
  device.scan = js.scan ?? null;
  device.target = js.target ?? prev.target;
  device.scan_target = js.scan_target ?? prev.scan_target;
  device.network = js.network ?? null;
  device.access = js.access ?? null;
  device.usbip = parseUsbIpStatus(js.usbip);
  device.loaded = true;
  for (const fn of [...listeners]) fn(prev);
}

function parseSnapshot(text: string): Parameters<typeof apply>[0] {
  const js = JSON.parse(text);
  if (!js || (typeof js.printer?.connected !== 'boolean' && typeof js.scan?.scanner !== 'boolean')) {
    throw new Error('missing device state');
  }
  return js;
}

export function connect(): () => void {
  let es: EventSource | null = null;
  let hasStream = false;
  let stopped = false;
  let poll: ReturnType<typeof setTimeout> | undefined;
  let retry: ReturnType<typeof setTimeout> | undefined;
  let inFlight: AbortController | null = null;
  const visible = () => document.visibilityState === 'visible';

  function schedulePoll(ms: number) {
    if (!stopped && !hasStream && visible() && !poll && !inFlight) {
      poll = setTimeout(() => {
        poll = undefined;
        void readState();
      }, ms);
    }
  }

  async function readState() {
    const request = new AbortController();
    inFlight = request;
    const timeout = setTimeout(() => request.abort(), 4000);
    try {
      const r = await fetch('/api/state', { cache: 'no-store', signal: request.signal });
      if (!r.ok) throw new Error('state request failed');
      const snapshot = parseSnapshot(await r.text());
      if (stopped || hasStream || !visible() || request.signal.aborted) return;
      device.polling = true;
      device.online = true;
      device.reconnecting = false;
      apply(snapshot);
    } catch {
      if (!stopped && !hasStream && visible()) {
        device.online = false;
        device.reconnecting = true;
      }
    } finally {
      clearTimeout(timeout);
      inFlight = null;
      schedulePoll(2500);
    }
  }

  function openStream() {
    clearTimeout(retry);
    retry = undefined;
    es?.close();
    try {
      const source = new EventSource('/events');
      es = source;
      source.addEventListener('state', (e) => {
        if (stopped || source !== es) return;
        let snapshot: Parameters<typeof apply>[0];
        try { snapshot = parseSnapshot((e as MessageEvent).data); }
        catch { return; }
        hasStream = true;
        clearTimeout(poll);
        poll = undefined;
        inFlight?.abort();
        device.polling = false;
        device.online = true;
        device.reconnecting = false;
        apply(snapshot);
      });
      source.onerror = () => {
        if (stopped || source !== es) return;
        hasStream = false;
        if (!device.polling) {
          device.online = false;
          device.reconnecting = true;
        }
        clearTimeout(poll);
        poll = undefined;
        schedulePoll(0);
        // A refused stream doesn't auto-reconnect; retry slowly while visible.
        if (source.readyState === EventSource.CLOSED && visible() && !retry) retry = setTimeout(openStream, 15000);
      };
    } catch {
      // Older browsers, or browsers where EventSource is disabled.
      es = null;
    }
    schedulePoll(1500);
  }

  function onVisibility() {
    if (!visible()) {
      clearTimeout(poll);
      clearTimeout(retry);
      poll = retry = undefined;
      inFlight?.abort();
    } else if (!es || es.readyState === EventSource.CLOSED) {
      openStream();
    } else {
      schedulePoll(0);
    }
  }

  document.addEventListener('visibilitychange', onVisibility);
  openStream();
  return () => {
    stopped = true;
    document.removeEventListener('visibilitychange', onVisibility);
    clearTimeout(poll);
    clearTimeout(retry);
    inFlight?.abort();
    es?.close();
  };
}

export function inkSummary(p: PrinterState | null): string {
  if (!p || !p.supplies.length) return '';
  return p.supplies.map((s) => `${supplyName(s.name)} ${s.level >= 0 ? s.level + '%' : '未知'}`).join(' · ');
}
