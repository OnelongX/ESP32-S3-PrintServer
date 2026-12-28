import { ui } from './ui.svelte';

type Diagnostics = {
  version: string; usb: string; knownBrand: string; knownModel: string;
  manufacturer: string; model: string; stage: string; driverMatch: boolean;
  driver: string; installed: string; autoDriver: string; runtimeStored: boolean;
};
type Snapshot = {
  initialized: boolean; online: boolean; ready: boolean; printing: boolean; status: string;
  report: null | {
    hdCapable?: boolean;
    lastJob?: { pages:number; totalMs:number; lastDpi:number; lastBpp:number; bytes:number; dual:boolean };
    net_ms:number; convert_ms:number; usb_ms:number;
    ip: string; ssid: string; state: number; jobs: number; native_busy: boolean;
    cups?: {generation:number;enabled:boolean;ready:boolean;busy:boolean;message:string;
      remotePrint?:boolean;remoteOnline?:boolean;remoteRoute?:'mono'|'cups'|''};
    diagnostics: Diagnostics; drivers: {key:string;download:boolean}[];
  };
};
type Job = {time:number; name:string; total:number; done:number; status:string};
export type PrintTask = {
  name: string;
  pages: number[];
  draw(index: number, cancelled: () => boolean): Promise<CanvasRenderingContext2D | import("./hp-page").PackedPage | null>;
  progress(done: number, total: number): void;
  finish(status: string, message: string): void;
};
declare global {
  interface Window {
    hpBridge: {print(task: PrintTask): Promise<void>; stop(): void};
  }
}

class Device {
  snapshot = $state.raw<Snapshot | null>(null);
  jobs = $state.raw<Job[]>([]);
  initialized = $derived(!!this.snapshot?.initialized);
  online = $derived(!!this.snapshot?.online);
  reconnecting = $derived(this.initialized && !this.online);
  polling = true;
  cups = $derived(this.snapshot?.report?.cups);
  cloud = $derived(this.snapshot?.report?.state === 5 && !!this.cups?.ready);
  ready = $derived(this.online && (!!this.snapshot?.ready || this.cloud));
  converting = $state(false);
  report = $derived(this.snapshot?.report);
  diag = $derived(this.report?.diagnostics);
  version = $derived(this.diag?.version || '');
  usb = $derived(this.diag?.usb || '');
  network = $derived({ipv4:this.report?.ip || ''});
  ssid = $derived(this.network.ipv4 && this.network.ipv4 !== '0.0.0.0' ? this.report?.ssid : '');
  printing = $derived(this.converting || this.online && (this.cups?.busy || this.snapshot?.printing || this.report?.native_busy || this.report?.state === 3));
  status = $derived(this.snapshot?.status || '等待读取设备');
  model = $derived.by(() => {
    const d = this.diag;
    if (!d?.usb) return '未检测到打印机';
    if (d.knownModel) return [d.knownBrand,d.knownModel].filter(Boolean).join(' ');
    const make = d.manufacturer || '';
    return (d.model || '').toLowerCase().startsWith(make.toLowerCase())
      ? d.model || d.usb : [make,d.model].filter(Boolean).join(' ');
  });
  driver = $derived.by(() => {
    const d = this.diag;
    if (!d?.usb) return '等待连接';
    if (this.cloud) return '云端 CUPS';
    if (this.cups?.remoteRoute === 'mono') return '扫码打印驱动';
    if (this.cups?.generation || !d.driverMatch) return '未匹配';
    if (this.report?.drivers?.find(it => it.key === d.driver)?.download === false) return '无需下载';
    if (d.runtimeStored || d.installed === d.driver) return '已安装';
    return d.autoDriver === 'fetching' ? '正在下载' : '待安装';
  });
  activity = $derived(!this.online ? '正在重连打印桥，请检查 Wi-Fi。' :
    this.cups?.generation && this.cups.enabled ? this.cups.message : this.report?.state === 7 ? '请先安装对应型号的 HP 官方驱动。' :
    !this.usb ? '请连接打印机的 USB 线并打开电源。' : this.diag?.stage || this.status);
}
export const device = new Device();

export function connect() {
  function state(event:Event) {
    const snapshot = (event as CustomEvent<Snapshot>).detail;
    device.snapshot = snapshot;
    if (!snapshot.initialized) {
      ui.printFile = ui.viewFile = null;
      ui.picker?.resolve([]);
      ui.picker = null;
      ui.toasts = [];
      device.jobs = [];
    }
  }
  function job(event:Event) {
    if (!device.initialized) return;
    const item = (event as CustomEvent<Job>).detail;
    device.jobs = [item,...device.jobs.filter(j => j.time !== item.time)].slice(0,50);
  }
  window.addEventListener('hp-state',state);
  window.addEventListener('hp-job',job);
  return () => {
    window.removeEventListener('hp-state',state);
    window.removeEventListener('hp-job',job);
  };
}

// Preserve native controls, selected files and listeners when switching routes.
export function mountControls(node: HTMLElement, ids: string[]) {
  const pool = document.getElementById('controls')!;
  const controls = ids.map(id => document.getElementById(id)!);
  node.append(...controls);
  return { destroy() { pool.append(...controls); } };
}
