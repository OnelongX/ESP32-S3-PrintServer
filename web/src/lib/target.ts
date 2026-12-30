import type { PrinterTargetState, ScanTargetState } from './device.svelte';

export interface TargetDriver {
  id: string;
  model: string;
  color: boolean;
}

export interface TargetConfigResponse extends PrinterTargetState {
  drivers: TargetDriver[];
}

export interface TargetProbeResult {
  ok: boolean;
  host: string;
  port: number;
  error: string;
  detected_model?: string;
  detected_driver?: string;
}

export interface ScanTargetProbeResult {
  ok: boolean;
  host: string;
  port: number;
  root: string;
  model?: string;
  error: string;
}

export const DEFAULT_TARGET_DRIVERS: TargetDriver[] = [
  { id: 'generic-pcl5e', model: 'Generic PCL5e Laser', color: false },
  { id: 'generic-pcl2', model: 'Generic PCL2 Laser', color: false },
  { id: 'generic-pcl3', model: 'Generic PCL3 Laser', color: false },
  { id: 'generic-pcl6', model: 'Generic PCL6-class Laser (legacy)', color: false },
  { id: 'generic-pcl-color', model: 'Generic PCL Color Laser', color: true },
  { id: 'generic-pclxl', model: 'Generic PCL 6 Laser', color: false },
  { id: 'generic-pclxl-color', model: 'Generic PCL 6 Color Laser', color: true },
  { id: 'generic-ps', model: 'Generic PostScript Printer', color: true },
  { id: 'generic-pclm', model: 'Generic PCLm Printer', color: true },
  { id: 'generic-ipp-pwg', model: 'Generic IPP / PWG Raster Printer', color: true },
  { id: 'generic-brlaser', model: 'Brother Laser (HBP)', color: false },
  { id: 'epson-lq630k', model: 'EPSON LQ-630K', color: false },
  { id: 'epson-l1110-escpr', model: 'Epson L1110 Series (ESC/P-R)', color: true },
  { id: 'epson-escpr', model: 'Epson ESC/P-R Inkjet', color: true },
  { id: 'samsung-ml1915', model: 'Samsung ML-1915', color: false },
  { id: 'samsung-ml191x-252x', model: 'Samsung ML-191x / ML-252x (QPDL v3)', color: false },
  { id: 'generic-spl2', model: 'Generic SPL2 / QPDL Laser', color: false },
  { id: 'hp-zjstream', model: 'HP LaserJet 1020 / ZjStream', color: false },
  { id: 'hp-zjstream-pro', model: 'HP LaserJet Pro P1102 / P1606 / ZjStream', color: false },
  { id: 'hp-zjstream-m1136', model: 'HP LaserJet Pro M1132 / M1136 MFP (ZjStream)', color: false },
  { id: 'hp-xqx', model: 'HP LaserJet P1005 / M1005 / XQX', color: false },
  { id: 'hp-deskjet1110', model: 'HP DeskJet 1110 / 1210 / 2130 series (PCL3GUI2 colour)', color: true },
  { id: 'hp-laser-mfp-1136-1188', model: 'HP Laser MFP 1136-1139 / 1188 (QPDL v3)', color: false },
  { id: 'canon-capt', model: 'Canon LBP2900 / CAPT', color: false },
  { id: 'canon-capt-lbp3000', model: 'Canon LBP3000 / CAPT', color: false },
  { id: 'canon-capt-v3', model: 'Canon LBP3010 / 3100 CAPT v3', color: false },
  { id: 'canon-capt-lbp6000', model: 'Canon LBP6000 / 6018 CAPT v3', color: false },
  { id: 'aiyin-t300', model: 'AiYin T300 (TSPL 300 dpi)', color: false },
  { id: 'thermal-tspl', model: 'Generic TSPL Label Printer', color: false },
  { id: 'thermal-zpl', model: 'Generic ZPL II Label Printer', color: false },
  { id: 'thermal-escpos-80', model: 'Generic ESC/POS 80mm Receipt', color: false },
  { id: 'thermal-escpos-58', model: 'Generic ESC/POS 58mm Receipt', color: false },
  { id: 'brother-mfc7360', model: 'Brother MFC-7360 series', color: false },
  { id: 'brother-hl2240', model: 'Brother HL-2240 series', color: false },
  { id: 'brother-hbp2260', model: 'Brother DCP-7080 / DCP-7180 / HL-2260 (HBP)', color: false },
  { id: 'brother-hl7x0', model: 'Brother HL-720/730', color: false },
  { id: 'brother-mfc7380', model: 'Brother MFC-7380', color: false },
  { id: 'brother-mfc7470d', model: 'Brother MFC-7470D', color: false },
  { id: 'canon-mg2500', model: 'Canon MG2500 series', color: true },
  { id: 'canon-capt-v1', model: 'Canon LBP-810 / 1120 / 1210 / 3200 CAPT v1', color: false },
  { id: 'canon-carps', model: 'Canon MF3110 / MF5700 / imageCLASS D300 Series (CARPS)', color: false },
  { id: 'canon-lbp6030', model: 'Canon LBP6030 / LBP6040 / LBP6018L / LBP6230 (UFR II LT)', color: false },
  { id: 'canon-ufrii-jbig', model: 'Canon i-SENSYS MF3010 (UFR II LT JBIG)', color: false },
  { id: 'canon-ufrii-jbig600', model: 'Canon LBP151 / LBP161 / LBP252 / MF4360 (UFR II JBIG)', color: false },
  { id: 'epson-escp2', model: 'Epson ESC/P2 Inkjet', color: true },
  { id: 'ricoh-ddst', model: 'Ricoh SP 112 / SP 201 (DDST)', color: false },
  { id: 'xerox-hbpl2', model: 'Fuji Xerox P205 / Phaser 3010 / Epson M1400 (HBPL2)', color: false },
  { id: 'xerox-hbpl2-color', model: 'Fuji Xerox CM205 / WorkCentre 6015 (HBPL2)', color: true },
  { id: 'hp-clj2600', model: 'HP Color LaserJet 1600 / 2600n / CP1215', color: true },
  { id: 'km-lavaflow', model: 'Konica Minolta magicolor / OKI C110 / Phaser 6115 (LAVAFLOW)', color: true },
  { id: 'km-opl', model: 'Konica Minolta magicolor 2480 MF (OPL)', color: true },
  { id: 'hp-cp1025-color', model: 'HP LaserJet Pro CP1025 / CP1025nw (color ZjStream)', color: true },
  { id: 'hp-laserjet-tank-260x', model: 'HP LaserJet Tank MFP 260x', color: false },
  { id: 'kyocera-kpsl', model: 'Kyocera FS-1040 / FS-1060DN / FS-1020MFP / FS-1120MFP (KPSL)', color: false },
  { id: 'oki-hiperc', model: 'OKI C301dn / C310dn / C3xxx / C5xxx (HIPERC)', color: true },
  { id: 'pantum-pl', model: 'Pantum P2506 / P2510 / M6506 Series (PL)', color: false },
  { id: 'samsung-qpdl1', model: 'Samsung ML-1510 / 1610 / 1710 / 2250 (QPDL v1)', color: false },
  { id: 'samsung-qpdl3', model: 'Samsung ML-1660 / 2160 / SCX-3400 / 4600 (QPDL v3)', color: false },
  { id: 'samsung-m2020', model: 'Samsung M2020 / M2070, HP Laser 100 / 130 (QPDL v3)', color: false },
  { id: 'samsung-scx4000', model: 'Samsung SCX-4100 / 4200 / 4300 / 4521F (QPDL v1 RLE)', color: false },
  { id: 'samsung-qpdl5', model: 'Samsung ML-1670 / 1860 / 1865 (QPDL v5)', color: false },
  { id: 'brother-dcp-l2548dw', model: 'Brother DCP-L2548DW', color: false },
  { id: 'hp-deskjet-2700', model: 'HP DeskJet 2700 / 2722 series', color: true },
  { id: 'generic-ipp-usb', model: 'Driverless Printer (IPP over USB)', color: true },
  { id: 'generic-urf-ippusb', model: 'IPP-USB UNIRAST W8 (reference)', color: false },
  { id: 'epson-l3110-urf', model: 'Epson EcoTank L3110 (URF IPP-USB)', color: false },
  { id: 'epson-l3150-urf', model: 'Epson EcoTank L3150 (URF IPP-USB)', color: false },
  { id: 'epson-l3250-urf', model: 'Epson EcoTank L3250 (URF IPP-USB)', color: false },
  { id: 'epson-l4168-urf', model: 'Epson EcoTank L4168 (URF IPP-USB)', color: false },
  { id: 'epson-l4268-urf', model: 'Epson EcoTank L4268 (URF IPP-USB)', color: false },
  { id: 'hp-m126a-urf', model: 'HP LaserJet Pro MFP M126a (URF IPP-USB)', color: false },
  { id: 'hp-m15w', model: 'HP LaserJet Pro M15w (URF IPP-USB)', color: false },
  { id: 'samsung-m2070-ref', model: 'Samsung Xpress M2070 (QPDL v2)', color: false },
  { id: 'samsung-ml2160-ref', model: 'Samsung ML-2160 Series (QPDL v2)', color: false },
  { id: 'samsung-scx3400-ref', model: 'Samsung SCX-3400 Series (QPDL v2)', color: false },
  { id: 'brother-dcp7080-jbig1', model: 'Brother DCP-7080 (standard JBIG1 Mode-1030)', color: false },
  { id: 'hp-qpdl3-jbig1', model: 'HP Laser 107w / Laser MFP 136w (QPDL v3 JBIG1)', color: false },
];

const DRIVER_LABELS: Record<string, string> = {
  'canon-g3010-ivec': '佳能 G3010 系列 / G3810（IVEC 彩色，待实机验证）',
  'generic-pcl5e': '通用黑白激光（PCL5e · 推荐多数网口机）',
  'generic-pcl2': '通用老式黑白激光（PCL2 / LaserJet II 类）',
  'generic-pcl3': '通用老式黑白激光（PCL3 / LaserJet III 类）',
  'generic-pcl6': '通用老式黑白激光（PCL4/5/6 兼容 · Gutenprint 路径）',
  'generic-pcl-color': '通用彩色激光（PCL Color / RGB · Gutenprint 路径）',
  'generic-pclxl': '通用黑白激光（PCL 6 / PCL-XL · 新款激光机）',
  'hp-laserjet-m125-m126': 'HP LaserJet Pro M125/M126（黑白 PCLmS）',
  'hp-color-laserjet-m153-m154': 'HP Color LaserJet M153-M154（彩色 PCL 6）',
  'generic-pclxl-color': '通用彩色激光（PCL 6 Color / PCL-XL）',
  'generic-ps': '通用 PostScript（彩色/黑白 · Level 2）',
  'generic-pclm': '通用 PCLm（PDF JPEG 条带 · 现代 Mopria 机型）',
  'generic-ipp-pwg': '通用 IPP / PWG Raster（端口 631 或 USB 7/1/4 免驱）',
  'generic-brlaser': 'Brother 黑白激光通用（HBP · HL/DCP/MFC）',
  'epson-lq630k': '爱普生 LQ-630K（针式 · A4 黑白 · 试验）',
  'epson-l1110-escpr': '爱普生 L1110 系列（ESC/P-R · 360 dpi）',
  'epson-escpr': '爱普生墨仓/喷墨（ESC/P-R · L/M/WF 系列）',
  'samsung-ml1915': 'Samsung ML-1915 (QPDL v3)',
  'samsung-ml191x-252x': 'Samsung ML-191x / ML-252x (QPDL v3)',
  'generic-spl2': '三星/施乐/戴尔黑白激光（SPL2 / QPDL）',
  'hp-zjstream': 'HP LaserJet 1020 / 1018 / 1005 / 1022 / M1319f（ZjStream · 需固件槽）',
  'hp-zjstream-pro': 'HP LaserJet Pro P1102 / P1106 / P1108 / P1566 / M1132（ZjStream Pro · 需先关闭 Smart Install）',
  'hp-zjstream-m1136': 'HP LaserJet Pro M1132 / M1136 一体机（ZjStream · 显式 PJL 语言切换）',
  'hp-xqx': 'HP LaserJet P1005 / P1006 / P1505 / M1005 / M1212nf（XQX · M1005 免固件，P100x/P1505 需固件槽）',
  'hp-deskjet1110': 'HP DeskJet 1110 / 1210 / 2130 系列（PCL3GUI2 · 彩色）',
  'canon-capt': '佳能 LBP2900 / 2900+（CAPT v2 双向协议）',
  'canon-capt-lbp3000': '佳能 LBP3000（CAPT 双向协议）',
  'canon-capt-v3': '佳能 LBP3010 / 3018 / 3100（CAPT v3 双向协议）',
  'canon-capt-lbp6000': '佳能 LBP6000 / 6018（CAPT v3 双向协议）',
  'aiyin-t300': '爱印 T300（TSPL · 100 × 150 mm · 300 dpi）',
  'thermal-tspl': '热敏面单/标签机（TSPL · 4x6 / 100x150mm 等）',
  'thermal-zpl': '热敏面单/标签机（Zebra ZPL II · 4x6 / 100x150mm 等）',
  'thermal-escpos-80': '热敏小票机 80mm（ESC/POS · 576 点宽）',
  'thermal-escpos-58': '热敏小票机 58mm（ESC/POS · 384 点宽）',
  'brother-mfc7360': 'Brother MFC-7360 / 7360N（HBP PCL）',
  'brother-hl2240': 'Brother HL-2240 / DCP-7055 / MFC-7360 类（HBP · 2010 版式）',
  'brother-hbp2260': 'Brother DCP-7080 / 7180 / HL-2260 / MFC-7480（HBP · 2014 版式）',
  'brother-hl7x0': 'Brother HL-720/730（旧 HBP / GDI 协议 · 试验）',
  'brother-mfc7380': 'Brother MFC-7380（HBP · 2014 版式）',
  'brother-mfc7470d': 'Brother MFC-7470D（BR-Script3）',
  'canon-mg2500': 'Canon PIXMA MG2500 / MG2580S',
  'canon-capt-v1': '佳能 LBP-810 / 1120 / 1210 / 3200（CAPT v1 双向协议）',
  'canon-carps': '佳能 MF3110 / MF5700 / imageCLASS D300（CARPS）',
  'canon-lbp6030': '佳能 LBP6030 / 6040 / 6018L / 6230（UFR II LT）',
  'canon-ufrii-jbig': '佳能 i-SENSYS MF3010（UFR II LT JBIG）',
  'canon-ufrii-jbig600': '佳能 LBP151 / 161 / 252 / MF4360（UFR II JBIG）',
  'epson-escp2': '爱普生 ESC/P2 喷墨（老机型 · 彩色）',
  'ricoh-ddst': '理光 SP 112 / SP 201（DDST · JBIG）',
  'xerox-hbpl2': '富士施乐 P205 / Phaser 3010 / 爱普生 M1400（HBPL2）',
  'xerox-hbpl2-color': '富士施乐 CM205 / WorkCentre 6015（HBPL2 彩色）',
  'hp-clj2600': 'HP Color LaserJet 1600 / 2600n / CP1215（彩色 JBIG）',
  'km-lavaflow': '柯尼卡美能达 magicolor / OKI C110 / Phaser 6115（LAVAFLOW）',
  'km-opl': '柯尼卡美能达 magicolor 2480 MF（OPL）',
  'hp-cp1025-color': 'HP LaserJet Pro CP1025 / CP1025nw（彩色 ZjStream）',
  'hp-laserjet-tank-260x': 'HP LaserJet Tank MFP 260x（PCLms）',
  'kyocera-kpsl': '京瓷 FS-1040 / 1060DN / 1020MFP / 1120MFP（KPSL）',
  'oki-hiperc': 'OKI C301dn / C310dn / C3xxx / C5xxx（HIPERC 彩色）',
  'pantum-pl': '奔图 P2506 / P2510 / M6506（PL）',
  'samsung-qpdl1': '三星 ML-1510 / 1610 / 1710 / 2250（QPDL v1）',
  'samsung-qpdl3': '三星 ML-1660 / 2160 / SCX-3400 / 4600（QPDL v3）',
  'samsung-m2020': '三星 M2020 / M2070、HP Laser 100 / 130（QPDL v3）',
  'samsung-scx4000': '三星 SCX-4100 / 4200 / 4300 / 4521F（QPDL v1 RLE）',
  'samsung-qpdl5': '三星 ML-1670 / 1860 / 1865（QPDL v5）',
  'brother-dcp-l2548dw': 'Brother DCP-L2548DW（PCL-XL · 仅单面）',
  'hp-deskjet-2700': 'HP DeskJet 2700 / 2722（USB IPP · PWG 彩色）',
  'generic-ipp-usb': '免驱打印机通用（IPP over USB）',
  'generic-urf-ippusb': 'IPP-USB UNIRAST W8（参考实现 · 需手动选择）',
  'epson-l3110-urf': '爱普生 L3110（URF · IPP-USB 参考实现）',
  'epson-l3150-urf': '爱普生 L3150（URF · IPP-USB 参考实现）',
  'epson-l3250-urf': '爱普生 L3250（URF · IPP-USB 参考实现）',
  'epson-l4168-urf': '爱普生 L4168（URF · IPP-USB 参考实现）',
  'epson-l4268-urf': '爱普生 L4268（URF · IPP-USB 参考实现）',
  'hp-m126a-urf': 'HP LaserJet Pro MFP M126a（URF · IPP-USB 参考实现）',
  'hp-m15w': 'HP LaserJet Pro M15w（URF · IPP over USB · vendor 接口）',
  'samsung-m2070-ref': '三星 Xpress M2070（QPDL v2 参考协议 · 需手动选择）',
  'samsung-ml2160-ref': '三星 ML-2160（QPDL v2 参考协议 · 需手动选择）',
  'samsung-scx3400-ref': '三星 SCX-3400（QPDL v2 参考协议 · 需手动选择）',
  'brother-dcp7080-jbig1': 'Brother DCP-7080（JBIG1 Mode-1030 参考协议 · 需手动选择）',
  'hp-qpdl3-jbig1': 'HP Laser 107w / MFP 136w（QPDL v3 JBIG1 参考协议 · 需手动选择）',
};

export function driverLabel(id: string, fallback = ''): string {
  return DRIVER_LABELS[id] ?? (fallback || id);
}

const HOST_RE = /^[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?(?:\.[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?)*$/;

export function validateNetTarget(rawHost: string, port: number): string | null {
  const host = rawHost.trim();
  if (!host) return '请输入网络打印机的 IP 地址或主机名';
  if (host.length > 63 || !HOST_RE.test(host)) return '主机名或 IP 格式无效（请勿包含 http:// 或端口号）';
  const low = host.toLowerCase();
  if (low === 'localhost' || low === 'localhost.localdomain') return '不能使用 localhost 本机回环地址';
  if (/^\d+(?:\.\d+){3}$/.test(host)) {
    const octets = host.split('.').map(Number);
    if (octets.some((o) => o < 0 || o > 255)) return 'IPv4 地址格式无效';
    if (octets[0] === 127 || host === '0.0.0.0' || host === '255.255.255.255' || (octets[0] >= 224 && octets[0] <= 239)) {
      return '不能使用本机回环、广播或组播 IP';
    }
  }
  if (!Number.isInteger(port) || port < 1 || port > 65535) return '端口必须在 1 到 65535 之间';
  return null;
}

export function validateNetScanTarget(rawHost: string, port: number, rawRoot = '/eSCL'): string | null {
  const hostErr = validateNetTarget(rawHost, port);
  if (hostErr) return hostErr;
  let root = (rawRoot || '/eSCL').trim();
  while (root.length > 1 && root.endsWith('/')) root = root.slice(0, -1);
  if (!root.startsWith('/') || root.length > 31 || root.includes('..') || root.includes('//') || !/^\/[A-Za-z0-9/_-]*$/.test(root)) {
    return 'eSCL 路径格式无效（例如 /eSCL）';
  }
  return null;
}

function authHeaders(): Record<string, string> {
  try {
    const token = localStorage.getItem('lanToken');
    return token ? { 'X-Print-Token': token } : {};
  } catch {
    return {};
  }
}

async function fetchAuth(url: string, init: RequestInit): Promise<Response> {
  let headers = { ...authHeaders(), ...(init.headers as Record<string, string> | undefined) };
  let r = await fetch(url, { ...init, headers });
  if (r.status === 401 && (await r.clone().json().catch(() => null))?.error === 'admin_required') {
    throw new Error('请先在设备设置中登录管理员账户。');
  }
  if (r.status === 401 && typeof window !== 'undefined' && typeof window.prompt === 'function') {
    const entered = window.prompt('此设备已启用局域网访问口令，请输入口令：');
    if (entered && entered.trim()) {
      const clean = entered.trim();
      try {
        localStorage.setItem('lanToken', clean);
      } catch {
        /* ignore */
      }
      headers = { ...headers, 'X-Print-Token': clean };
      r = await fetch(url, { ...init, headers });
    }
  }
  return r;
}

export async function fetchTargetConfig(): Promise<TargetConfigResponse> {
  const r = await fetch('/api/printer-target', { cache: 'no-store' });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error || `读取连接配置失败（HTTP ${r.status}）`);
  return js as TargetConfigResponse;
}

export async function saveTargetConfig(payload: {
  mode: 'usb' | 'net';
  host: string;
  port: number;
  driver: string;
}): Promise<PrinterTargetState> {
  const r = await fetchAuth('/api/printer-target', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(payload),
  });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error || `保存配置失败（HTTP ${r.status}）`);
  return js as PrinterTargetState;
}

export interface PrinterFwStatus {
  supported: boolean;
  stored: boolean;
  vid: number;
  pid: number;
  name: string;
  size: number;
  crc32: string;
  usb_needs_fw: boolean;
  busy: boolean;
  eligible: boolean;
  model: string;
  blocked_reason: string;
  connected_vid?: number;
  connected_pid?: number;
  connected_model?: string;
  dual_slot?: boolean;
  last_upload: 'idle' | 'queued' | 'uploading' | 'checking' | 'sent_unconfirmed' | 'compat_ready' | 'ready' | 'ok' | 'failed';
  last_error: string;
  partition_size?: number;
  download_enabled?: boolean;
  device_enrollment_supported?: boolean;
  download_state?: 'idle' | 'downloading' | 'cached' | 'failed';
  download_error?: string;
  download_received?: number;
  download_total?: number;
  download_retry_after?: number;
}

export async function testTargetConnection(host: string, port: number): Promise<TargetProbeResult> {
  const r = await fetchAuth('/api/printer-target/test', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ host, port }),
  });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error || `连接测试失败（HTTP ${r.status}）`);
  return js as TargetProbeResult;
}

export async function fetchPrinterFwStatus(): Promise<PrinterFwStatus> {
  const r = await fetch('/api/printer-fw', { cache: 'no-store' });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error || `读取固件槽状态失败（HTTP ${r.status}）`);
  return js as PrinterFwStatus;
}

export async function setPrinterFwAuto(enabled: boolean): Promise<PrinterFwStatus> {
  const r = await fetchAuth(`/api/printer-fw/auto?enabled=${enabled ? '1' : '0'}`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/x-espprint-settings' },
  });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error ? printerFwMessage(js.error) : `在线固件设置失败（HTTP ${r.status}）`);
  return js as PrinterFwStatus;
}

export async function requestPrinterFwEnrollment(): Promise<string> {
  const r = await fetchAuth('/api/printer-fw/authorization', {
    method: 'POST',
    cache: 'no-store',
    headers: { 'Content-Type': 'application/x-espprint-settings' },
  });
  const js = await r.json().catch(() => null);
  if (!r.ok || typeof js?.enrollment_id !== 'string' || !/^[a-f0-9]{64}$/.test(js.enrollment_id)) {
    throw new Error(js?.error ? printerFwMessage(js.error) : `无法获取登记码（HTTP ${r.status}）`);
  }
  return js.enrollment_id;
}

export async function retryPrinterFwDownload(): Promise<PrinterFwStatus> {
  const r = await fetchAuth('/api/printer-fw/retry', {
    method: 'POST',
    headers: { 'Content-Type': 'application/x-espprint-settings' },
  });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error ? printerFwMessage(js.error) : `在线固件重试失败（HTTP ${r.status}）`);
  return js as PrinterFwStatus;
}

export async function downloadPrinterFw(pid: number): Promise<PrinterFwStatus> {
  if (!PRINTER_FW_MODELS.some((model) => model.pid === pid)) throw new Error('请选择已核验的 HP 冷启动打印机型号');
  const params = new URLSearchParams({ pid: pid.toString(16).padStart(4, '0') });
  const r = await fetchAuth(`/api/printer-fw/download?${params.toString()}`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/x-espprint-settings' },
  });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error ? printerFwMessage(js.error) : `在线下载打印机固件失败（HTTP ${r.status}）`);
  return js as PrinterFwStatus;
}

export function printerFwDownloadLabel(status: PrinterFwStatus): string {
  if (status.download_state === 'downloading') {
    const got = status.download_received ?? 0;
    const total = status.download_total ?? 0;
    if (total > 0 && got > 0) {
      const pct = Math.min(100, Math.round((got * 100) / total));
      return `正在在线下载固件（${pct}% · ${Math.round(got / 1024)} / ${Math.round(total / 1024)} KiB）`;
    }
    return got > 0 ? `正在在线下载固件（已接收 ${Math.round(got / 1024)} KiB）` : '正在连接官方固件源并下载…';
  }
  if (status.download_state === 'cached') return '在线固件已下载并校验入槽';
  if (status.download_state === 'failed') {
    return `在线下载未完成：${printerFwMessage(status.download_error || '')}`;
  }
  return '';
}

export const PRINTER_FW_MODELS = [
  { pid: 0x4117, model: 'HP LaserJet 1018' },
  { pid: 0x2b17, model: 'HP LaserJet 1020' },
  { pid: 0x1317, model: 'HP LaserJet 1005' },
  { pid: 0x3d17, model: 'HP LaserJet P1005' },
  { pid: 0x3e17, model: 'HP LaserJet P1006' },
  { pid: 0x4817, model: 'HP LaserJet P1007' },
  { pid: 0x4917, model: 'HP LaserJet P1008' },
  { pid: 0x3f17, model: 'HP LaserJet P1505' },
] as const;

// Legacy device builds may still report historical `ok`; never treat it as readiness.
export function printerFwDeliveryLabel(status: PrinterFwStatus): string {
  if (status.last_upload === 'queued') return '正在初始化，等待 USB 空闲';
  if (status.last_upload === 'checking') return '固件已发送，等待打印机就绪';
  if (status.last_upload === 'compat_ready') return '固件已完整发送，USB 端口就绪，已允许兼容打印（未确认固件版本，请试打）';
  if (status.last_upload === 'sent_unconfirmed') return '已下发，待确认；未放行打印';
  if (status.last_upload === 'ready' && !status.usb_needs_fw) return '已确认固件就绪（请以实际出纸为准）';
  if (status.last_upload === 'uploading') return '正在通过 USB 下发固件';
  if (status.last_upload === 'failed') return '最近 USB 固件下发未成功';
  if (status.usb_needs_fw) return '当前连接仍需固件，等待下发';
  if (status.last_upload === 'ok') return '最近一次 USB 固件传输完成（不代表打印机已接受或打印成功）';
  return '当前未报告需要冷启动固件';
}

export function printerFwMessage(reason: string): string {
  if (!reason) return '';
  if (reason.includes('upload timed out')) return '上传超时，原缓存未更改，请待设备空闲后重试';
  if (reason.includes('app update confirmation pending')) return 'OnePrint 正在确认系统更新，请稍后再更改打印机固件缓存';
  if (reason.includes('legacy firmware overlaps delete marker')) return '旧缓存占用了删除标记所在区域，未清除；请联系维护人员';
  if (reason.includes('USB printer identity conflict')) return 'USB 描述符与打印机返回的身份信息不一致，未下发冷启动固件';
  if (reason.includes('cannot confirm USB printer ID')) {
    const detail = reason.includes('ESP_ERR_TIMEOUT') ? '读取 USB 身份超时'
      : reason.includes('ESP_ERR_INVALID_SIZE') ? 'USB 身份响应为空、格式异常或不完整'
      : reason.includes('ESP_ERR_NO_MEM') ? '读取 USB 身份时内存不足'
      : reason.includes('ESP_ERR_INVALID_STATE') ? 'USB 接口忙、连接变化或任务取消'
      : reason.includes('ESP_FAIL') ? 'USB 控制传输失败'
      : '无法确认 USB 打印机身份';
    return detail + '，未下发冷启动固件';
  }
  if (reason.includes('cannot spawn firmware supervisor')) return '无法启动冷启动固件任务，请检查设备状态';
  if (reason.includes('not retried automatically')) return 'USB 下发已中断，本次连接不会自动重发。请重启打印机，待重新识别后再试';
  if (reason.includes('firmware model does not match')) return '固件目标与当前 USB 打印机不匹配，未更改缓存';
  if (reason.includes('firmware USB queue unavailable')) return '等待初始化获取 USB 超时或队列不可用，请检查打印机并重试';
  if (reason.includes('USB attachment changed')) return 'USB 连接已变化或打印机不再需要固件，未确认下发成功';
  if (reason.includes('invalid firmware slot')) return '固件缓存无效，请重新上传已核验版本';
  if (reason.includes('cannot spawn upload task')) return '无法创建固件下发任务，请待设备空闲后重试';
  if (reason.includes('legacy wildcard')) return '旧固件未绑定型号，已禁止自动下发；请选择型号重新上传';
  if (reason.includes('model not reviewed')) return '该型号的冷启动固件尚未核验，已禁止自动下发';
  if (reason.includes('length does not match')) return '固件大小与所选型号不符，原缓存未更改';
  if (reason.includes('SHA-256 not reviewed')) return '缓存内容不在所选型号的已核验版本中，已禁止自动下发';
  if (reason.includes('incomplete or unreviewed')) return '文件接收不完整，或不是所选型号的已核验固件版本；原缓存未更改';
  if (reason.includes('explicit reviewed printer model') || reason.includes('select an explicit reviewed')) return '请明确选择已核验的 HP 冷启动打印机型号';
  if (reason.includes('network time not synchronized')) return '设备尚未完成网络校时，请等待几秒后重试';
  if (reason.includes('HTTPS connection failed') || reason.includes('download headers') || reason.includes('download read') || reason.includes('download incomplete')) {
    return '无法连接固件下载服务器或传输中断，请检查设备外网连接后重试';
  }
  if (reason.includes('download canceled or timed out')) return '在线下载已取消或超时，原缓存未更改，请稍后重试';
  if (reason.includes('out of memory')) return '设备内存不足，原缓存未更改，请待设备空闲后重试';
  if (reason.includes('legacy firmware may exceed')) return '无法准备备用槽。若旧缓存跨越两个槽，请先确认不再需要旧缓存，再手动清除';
  if (reason.includes('flash write or verification failed')) return 'Flash 写入或回读校验失败，请刷新并检查已提交的缓存';
  if (reason.includes('online settings busy')) return '在线固件设置正在保存或提交，请稍后重试';
  if (reason.includes('online download not enabled')) return '在线固件下载未开启';
  if (reason.includes('cooldown')) return '刚才尝试失败，正在冷却；请稍后重试';
  if (reason.includes('device must be online')) return '请先让设备连入 Wi-Fi，并等待设备启动完成';
  if (reason.includes('device not enrolled')) return '该设备尚未获授权，请联系管理员或手动上传打印机固件';
  if (reason.includes('device not authorized')) return '设备未获该型号授权，或服务器尚未提供该型号的固件；也可手动上传';
  if (reason.includes('no approved online firmware')) return '官方目录暂无可下载的固件，可继续手动上传';
  if (reason.includes('adapter signature')) return '官方清单校验失败，请检查设备时间或联系维护人员';
  if (reason.includes('fallback firmware SHA-256')) return '备用固件校验失败，已阻止下发，请勿强行使用其他版本';
  if (reason.includes('printer busy')) return '设备正忙，请稍后重试';
  if (reason.includes('invalid firmware name')) return '固件文件名无效或过长，请缩短文件名后重试';
  if (reason.includes('partition unavailable')) return '设备没有可用的打印机固件分区';
  if (reason.includes('unauthorized')) return '身份验证失败，请检查管理令牌';
  return /[\u3400-\u9fff]/.test(reason) ? reason : '冷启动固件操作失败，请检查设备状态后重试';
}

export async function uploadPrinterFw(file: File, pid: number): Promise<PrinterFwStatus> {
  if (!PRINTER_FW_MODELS.some((model) => model.pid === pid)) throw new Error('请选择已核验的 HP 冷启动打印机型号');
  const params = new URLSearchParams({ name: file.name || 'sihp-coldboot.dl' });
  params.set('pid', pid.toString(16).padStart(4, '0'));
  const r = await fetchAuth(`/api/printer-fw?${params.toString()}`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/octet-stream' },
    body: file,
  });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error ? printerFwMessage(js.error) : `上传打印机固件失败（HTTP ${r.status}）`);
  return js as PrinterFwStatus;
}

export async function deletePrinterFw(): Promise<PrinterFwStatus> {
  const r = await fetchAuth('/api/printer-fw', { method: 'DELETE' });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error ? printerFwMessage(js.error) : `清除固件失败（HTTP ${r.status}）`);
  return js as PrinterFwStatus;
}

export async function fetchScanTargetConfig(): Promise<ScanTargetState> {
  const r = await fetch('/api/scan-target', { cache: 'no-store' });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error || `读取扫描连接配置失败（HTTP ${r.status}）`);
  return js as ScanTargetState;
}

export async function saveScanTargetConfig(payload: {
  mode: 'usb' | 'net';
  host: string;
  port: number;
  root: string;
}): Promise<ScanTargetState> {
  const r = await fetchAuth('/api/scan-target', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(payload),
  });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error || `保存扫描配置失败（HTTP ${r.status}）`);
  return js as ScanTargetState;
}

export async function testScanTargetConnection(host: string, port: number, root: string): Promise<ScanTargetProbeResult> {
  const r = await fetchAuth('/api/scan-target/test', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ host, port, root }),
  });
  const js = await r.json().catch(() => null);
  if (!r.ok || !js) throw new Error(js?.error || `连接测试失败（HTTP ${r.status}）`);
  return js as ScanTargetProbeResult;
}

export interface PrintQueue {
  id: number;
  mode: 'usb' | 'net';
  name: string;
  host: string;
  port: number;
  driver: string;
  color: boolean;
  papers: number;
  dpi300: boolean;
  dpi600: boolean;
}

export interface PrintQueues {
  defaultDpi?: 300 | 600;
  dpi300?: boolean;
  dpi600?: boolean;
  token: string;
  maxNetwork: number;
  queues: PrintQueue[];
  drivers: string[];
}

const QUEUES_URL = '/api/settings/printer-queues';

export async function fetchPrintQueues(signal?: AbortSignal): Promise<PrintQueues | null> {
  const r = await fetch(QUEUES_URL, { cache: 'no-store', signal });
  if (r.status === 404) return null; // Older firmware and development capture mode.
  if (!r.ok) throw new Error(`无法读取打印机列表（HTTP ${r.status}）`);
  return r.json();
}

export async function updatePrintQueue(token: string, action: 'save' | 'delete', id: number,
  fields?: {name: string; host: string; port: number; driver: string}): Promise<void> {
  const body = new URLSearchParams({token, action, id: String(id), name: fields?.name ?? '',
    host: fields?.host ?? '', port: fields ? String(fields.port) : '', driver: fields?.driver ?? ''});
  const r = await fetchAuth(QUEUES_URL, {
    method: 'POST', headers: {'Content-Type': 'application/x-espprint-settings'}, body,
  });
  if (r.ok) return;
  const js = await r.json().catch(() => null);
  const errors: Record<string, string> = {
    invalid_queue: '名称、地址、端口或驱动不正确，请检查后重试。', duplicate_target: '这个地址和端口已添加。',
    unknown_queue: '打印机列表已更改，请刷新后重试。', queue_limit: '已达到网络打印机数量上限。',
    busy: '设备正在维护或打印，请稍后重试。', save_failed: '写入设备配置失败。', unauthorized: '局域网访问口令不正确。',
  };
  throw new Error(errors[js?.error] ?? `无法保存打印机配置（HTTP ${r.status}）`);
}
