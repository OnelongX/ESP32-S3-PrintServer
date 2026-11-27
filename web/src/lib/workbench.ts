import { printerMessage, scanPhase } from './zh';
import type { PrinterState, PrinterTargetState, ScanState } from './device.svelte';

type Snapshot = {
  online: boolean;
  reconnecting: boolean;
  printer: PrinterState | null;
  scan: ScanState | null;
  target?: PrinterTargetState | null;
};

export function overview({ online, reconnecting, printer: p, scan: s, target }: Snapshot) {
  const bridge = online ? '在线' : reconnecting ? '正在重连' : '连接中';
  if (target?.mode === 'net') {
    const usb = !online || !p ? '待确认' : target.probe === 'failed' ? `网络未通 · ${target.host}` : `网络 ${target.host}:${target.port}`;
    const model = online && p?.connected ? p.model || '网络打印机' : '网络打印机';
    let activity: string;
    if (!online) activity = reconnecting ? '暂时收不到设备状态，请确认手机或电脑仍在同一局域网。' : '正在读取打印桥状态…';
    else if (!p) activity = '暂未收到打印机状态。';
    else if (p.state === 'processing') activity = '正在打印，可在「文件打印」查看作业。';
    else if (target.probe === 'failed') activity = '已配置网络打印机，最近一次连通测试未通过，可在「文件打印」检查 IP。';
    else activity = '设备空闲（网络打印模式）';
    const scanner = !online ? '待确认' : '网络模式未启用';
    return { bridge, usb, model, activity, scanner };
  }
  const usb = !online || !p ? '待确认' : p.connected ? '已匹配' : '未匹配';
  const model = online && p?.connected ? p.model || 'USB 打印机' : 'USB 打印机';
  let activity: string;
  if (!online) activity = reconnecting ? '暂时收不到设备状态，请确认手机或电脑仍在同一局域网。' : '正在读取打印桥状态…';
  else if (s?.reconnect_usb) activity = 'USB 传输未结束，请拔插打印机的 USB 线后再试。';
  else if (!p) activity = '暂未收到打印机状态。';
  else if (!p.connected) activity = '未匹配到打印驱动，可打开「USB 诊断」查看设备是否已枚举。';
  else if (s?.state === 'scanning') activity = s.lines && s.height ? `正在扫描 · ${Math.min(100, Math.round(100 * s.lines / s.height))}%` : '正在等待扫描仪开始传输…';
  else if (p.state === 'stopped' || p.reasons.some(r => r.endsWith('-error'))) activity = `打印机需要处理：${printerMessage(p.message)}`;
  else if (p.state === 'processing') activity = '正在打印，可在「文件打印」查看作业。';
  else if (s?.state === 'failed') activity = `上次扫描失败${s.phase ? `（${scanPhase(s.phase)}）` : ''}，可在「网页扫描」查看详情。`;
  else activity = '设备空闲';
  const scanner = !online || !s ? '待确认' : s.reconnect_usb ? '请重连 USB' : !p?.connected || !s.scanner ? '未检测到' : '已识别';
  return { bridge, usb, model, activity, scanner };
}
