// Just enough IPP (RFC 8010/8011) to print from the browser: requests are
// built here and POSTed to /ipp/print, the device's own printer URI.

export const OP = {
  PRINT_JOB: 0x0002,
  CANCEL_JOB: 0x0008,
  GET_JOB_ATTRIBUTES: 0x0009,
  IDENTIFY_PRINTER: 0x003c,
} as const;

const TAG = {
  OPERATION: 0x01,
  JOB: 0x02,
  END: 0x03,
  INTEGER: 0x21,
  BOOLEAN: 0x22,
  ENUM: 0x23,
  TEXT: 0x41,
  NAME: 0x42,
  KEYWORD: 0x44,
  URI: 0x45,
  CHARSET: 0x47,
  LANGUAGE: 0x48,
  MIMETYPE: 0x49,
} as const;

type Value = { tag: number; value: string | number };

const enc = new TextEncoder();
let requestId = 1;

export function printQueuePath(queue = 0): string {
  return queue ? `/ipp/queues/${queue}` : '/ipp/print';
}

export function printerUri(queue = 0): string {
  return `ipp://${location.host}${printQueuePath(queue)}`;
}

// operation attributes after charset / language, in order
export function encodeRequest(op: number, attrs: [string, Value][], jobAttrs: [string, Value][] = []): Uint8Array {
  const parts: number[] = [];
  const u16 = (v: number) => parts.push((v >> 8) & 0xff, v & 0xff);
  const bytes = (b: Uint8Array) => {
    for (const x of b) parts.push(x);
  };
  const attr = (name: string, v: Value) => {
    parts.push(v.tag);
    const n = enc.encode(name);
    u16(n.length);
    bytes(n);
    if (typeof v.value === 'number') {
      u16(4);
      const x = v.value;
      parts.push((x >>> 24) & 0xff, (x >>> 16) & 0xff, (x >>> 8) & 0xff, x & 0xff);
    } else {
      const s = enc.encode(v.value);
      u16(s.length);
      bytes(s);
    }
  };
  parts.push(2, 0); // IPP 2.0
  u16(op);
  const id = requestId++;
  parts.push((id >>> 24) & 0xff, (id >>> 16) & 0xff, (id >>> 8) & 0xff, id & 0xff);
  parts.push(TAG.OPERATION);
  attr('attributes-charset', { tag: TAG.CHARSET, value: 'utf-8' });
  attr('attributes-natural-language', { tag: TAG.LANGUAGE, value: 'en' });
  for (const [n, v] of attrs) attr(n, v);
  if (jobAttrs.length) {
    parts.push(TAG.JOB);
    for (const [n, v] of jobAttrs) attr(n, v);
  }
  parts.push(TAG.END);
  return new Uint8Array(parts);
}

export interface IppResponse {
  status: number;
  attrs: Record<string, (string | number | boolean)[]>;
}

export function decodeResponse(buf: ArrayBuffer): IppResponse {
  const d = new DataView(buf);
  const b = new Uint8Array(buf);
  const dec = new TextDecoder();
  if (b.length < 9) throw new Error('IPP 应答不完整');
  const status = d.getUint16(2);
  const attrs: IppResponse['attrs'] = {};
  let p = 8;
  let name = '';
  while (p < b.length) {
    const tag = b[p++];
    if (tag === TAG.END) break;
    if (tag < 0x10) continue; // group delimiter
    const nl = d.getUint16(p);
    p += 2;
    if (nl) name = dec.decode(b.subarray(p, p + nl));
    p += nl;
    const vl = d.getUint16(p);
    p += 2;
    const raw = b.subarray(p, p + vl);
    p += vl;
    let v: string | number | boolean;
    if ((tag === TAG.INTEGER || tag === TAG.ENUM) && vl === 4) v = d.getInt32(p - 4);
    else if (tag === TAG.BOOLEAN) v = raw[0] !== 0;
    else if (tag >= 0x40) v = dec.decode(raw);
    else continue; // collections etc.: not needed here
    (attrs[name] ||= []).push(v);
  }
  return { status, attrs };
}

// Print-Job can return successful-ok even for a job canceled by another client.
export function printJobOutcome(r: IppResponse): 'completed' | 'canceled' | 'unconfirmed' {
  if (!statusOk(r.status)) throw new Error(statusText(r));
  switch (r.attrs['job-state']?.[0]) {
    case 7: return 'canceled';
    case 8: throw new Error('打印作业异常终止，请查看打印机面板');
    case 9: return 'completed';
    default: return 'unconfirmed';
  }
}

export function statusOk(status: number): boolean {
  return status < 0x100;
}

const STATUS_TEXT: Record<number, string> = {
  0x0400: '打印请求无效',
  0x0406: '找不到对应的打印作业',
  0x040a: '不支持此文档格式',
  0x0506: '打印机暂不接收作业',
  0x0507: '打印机忙',
  0x0504: '打印机报告故障',
};

const STATUS_DETAIL = new Map([
  ['Printer not connected', '未连接打印机'], ['Printer is busy', '打印机忙'],
  ['Printer firmware initialization timed out', '等待打印机固件初始化超时，请在打印机页面查看下发状态。'],
  ['Missing last-document', '打印请求缺少结束标记'], ['Job does not accept documents', '此作业不再接收文档'],
]);

export function statusText(r: IppResponse): string {
  const msg = r.attrs['status-message']?.[0];
  return (typeof msg === 'string' ? STATUS_DETAIL.get(msg) : undefined)
    || STATUS_TEXT[r.status] || `IPP 状态码 0x${r.status.toString(16).padStart(4, '0')}`;
}

function user(): string {
  return 'Web browser';
}

export function printJobRequest(jobName: string, format: string, queue = 0): Uint8Array {
  return encodeRequest(OP.PRINT_JOB, [
    ['printer-uri', { tag: TAG.URI, value: printerUri(queue) }],
    ['requesting-user-name', { tag: TAG.NAME, value: user() }],
    ['job-name', { tag: TAG.NAME, value: jobName.slice(0, 60) }],
    ['document-format', { tag: TAG.MIMETYPE, value: format }],
  ]);
}

async function call(body: Uint8Array, queue = 0): Promise<IppResponse> {
  const r = await fetch(printQueuePath(queue), {
    method: 'POST',
    headers: { 'Content-Type': 'application/ipp' },
    body: body as BodyInit,
  });
  if (r.status === 403) throw new Error('当前设备未获打印权限，请检查设备访问控制。');
  if (!r.ok) throw new Error(`请求失败（HTTP ${r.status}）`);
  return decodeResponse(await r.arrayBuffer());
}

export async function cancelJob(id: number, queue = 0): Promise<IppResponse> {
  return call(
    encodeRequest(OP.CANCEL_JOB, [
      ['printer-uri', { tag: TAG.URI, value: printerUri(queue) }],
      ['job-id', { tag: TAG.INTEGER, value: id }],
      ['requesting-user-name', { tag: TAG.NAME, value: user() }],
    ]), queue,
  );
}

export async function identifyPrinter(): Promise<IppResponse> {
  return call(
    encodeRequest(OP.IDENTIFY_PRINTER, [
      ['printer-uri', { tag: TAG.URI, value: printerUri() }],
      ['requesting-user-name', { tag: TAG.NAME, value: user() }],
    ]),
  );
}
