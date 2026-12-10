// Known-issue diagnosis from the device's USB diagnostic ring and identity.
// Rules are ordered; the first match wins. The support page shows the result
// instead of raw JSON, and the raw report stays available in the details.

const RULES = [
  {
    id: 'scan-read-image',
    severity: 'high',
    title: '扫描读图阶段 USB 传输中断',
    match: (p, d, ev) => ev.some(e => e.kind === 'scan_failed' && e.label === 'read_image'),
    steps: [
      '换一根短 USB 线，直插设备后置 USB 口（不要用前面板或延长线）',
      '若仍失败，用带独立供电的 USB 集线器再试',
      '用 150 dpi 复测；成功后记录机型，提交到云端打印机目录',
    ],
  },
  {
    id: 'scan-startjob',
    severity: 'high',
    title: '扫描启动命令写入失败（StartJob）',
    match: (p, d, ev) => ev.some(e => e.kind === 'scan_failed' && e.label === 'StartJob'),
    steps: [
      '拔插打印机 USB，确认重新识别后再扫描',
      '换 USB 线/换口；确认打印机面板无缺墨、卡纸等错误',
      '仍失败时记录机型与 USB 端点，提交到云端目录评估',
    ],
  },
  {
    id: 'scan-failed',
    severity: 'medium',
    title: '扫描失败',
    match: (p, d, ev) => ev.some(e => e.kind === 'scan_failed'),
    steps: ['查看扫描阶段与端点', '拔插 USB 后复测一次', '持续失败请提交诊断包'],
  },
  {
    id: 'usb-flapping',
    severity: 'high',
    title: 'USB 反复重连',
    match: (p, d, ev) => ev.filter(e => e.kind === 'attach').length >= 3 ||
      ev.filter(e => e.kind === 'reconnect').length >= 2,
    steps: [
      'USB 供电或线材不稳：换线、直插、避免延长线',
      '大功率打印机建议用带供电的集线器',
      '复测后若仍反复重连，记录发生时的打印/扫描动作',
    ],
  },
  {
    id: 'usb-transfer-error',
    severity: 'high',
    title: 'USB 传输错误',
    match: (p, d, ev) => ev.some(e => e.kind === 'transfer' && e.b === 1),
    steps: ['换短线直插后复测', '确认打印机供电与面板状态', '仍失败请提交诊断包'],
  },
  {
    id: 'usb-timeout',
    severity: 'medium',
    title: 'USB 传输超时',
    match: (p, d, ev) => ev.some(e => e.kind === 'timeout'),
    steps: ['检查 USB 线与供电', '重启打印机后复测', '持续超时请提交诊断包'],
  },
  {
    id: 'usb-open-failed',
    severity: 'high',
    title: '无法打开打印机接口',
    match: (p, d, ev) => ev.some(e => e.kind === 'open_failed'),
    steps: ['确认打印机未被其他程序占用', '重启打印桥后复测', '仍失败请提交诊断包'],
  },
  {
    id: 'no-print',
    severity: 'high',
    title: '未检测到打印接口',
    match: (p, d, ev) => ev.some(e => e.kind === 'no_print'),
    steps: ['确认机型支持打印', '换 USB 口/线后复测', '记录机型到云端目录评估'],
  },
  {
    id: 'no-scan',
    severity: 'medium',
    title: '未检测到扫描接口',
    match: (p, d, ev) => ev.some(e => e.kind === 'no_scan' || e.kind === 'scan_claim_failed'),
    steps: ['该机型可能只有打印功能', '确认扫描仪接口未被占用', '记录机型到云端目录评估'],
  },
  {
    id: 'usb-detached',
    severity: 'high',
    title: '打印机已掉线',
    match: (p, d, ev) => !d.claimed && ev.some(e => e.kind === 'detach'),
    steps: ['检查 USB 线与打印机电源', '重新插拔并确认设备状态', '仍掉线请提交诊断包'],
  },
  {
    id: 'unsupported-model',
    severity: 'medium',
    title: '机型暂未匹配驱动',
    match: (p, d) => p.vid && p.pid && !p.driver,
    steps: [
      '该机型已记录到云端候选，等待目录/适配',
      '先尝试云端转码（若该机型在受控转码列表内）',
      '不要反复重试同一任务',
    ],
  },
];

export function diagnose(report) {
  const p = report?.printer || {};
  const d = report?.diagnostics || {};
  const events = Array.isArray(d.events) ? d.events : [];
  for (const rule of RULES) {
    if (rule.match(p, d, events)) {
      return { id: rule.id, severity: rule.severity, title: rule.title, steps: rule.steps };
    }
  }
  return {
    id: 'ok',
    severity: 'ok',
    title: '未发现已知问题',
    steps: ['设备状态正常；如仍有问题，请上传诊断包。'],
  };
}
