// Translate device tokens at the display boundary, not in JSON/IPP/eSCL.
type Labels = Readonly<Record<string, string>>;
const label = (labels: Labels, key: string, fallback: string) => Object.prototype.hasOwnProperty.call(labels, key) ? labels[key] : fallback;

const PRINTER: Labels = {
  'Ready': '就绪', 'Scanning': '正在扫描', 'Printing': '正在打印',
  'Printer not connected': '未连接打印机', 'Printer is busy': '打印机忙',
  'Printer firmware initialization pending': '正在初始化，等待打印机固件就绪',
  'Out of paper': '缺纸', 'Paper jam': '卡纸', 'Cover open': '机盖未关',
  'Ink low': '墨量不足', 'Ink cartridge empty or missing': '墨盒已用尽或未安装',
  'Reconnect printer USB after scan timeout': '扫描超时，请拔插打印机 USB 线',
  'Dev mode: jobs are not printed': '开发模式：不向打印机发送作业',
};
export const printerMessage = (key: string) => label(PRINTER, key, '请查看打印机面板');

const REASONS: Labels = {
  'none': '无异常', 'marker-supply-low-warning': '墨量不足',
  'marker-supply-empty-error': '墨盒已用尽或未安装',
  'media-empty-error': '缺纸，请装入纸张', 'media-jam-error': '卡纸',
  'cover-open-error': '机盖未关', 'offline-report': '未连接打印机',
};
export const printerReason = (key: string) => label(REASONS, key, '打印机状态异常，请查看面板');
export const supplyName = (key: string) => label({Black:'黑色', Color:'彩色', Toner:'碳粉'}, key, '耗材');
export const jobName = (key: string) => !key || key === 'Untitled' ? '未命名作业' : key;
export const jobUser = (key: string) => key === 'Web browser' ? '网页' : key;

const PHASES: Labels = {
  acquire:'获取设备', StartJob:'初始化扫描作业', ModeShift:'切换扫描模式', interrupt:'等待设备就绪',
  session:'建立扫描会话', gamma:'设置色调曲线', parameters:'设置扫描参数', start_scan:'启动扫描',
  calibration:'校准扫描仪', read_image:'读取图像', close_session:'关闭扫描会话', EndJob:'结束扫描作业',
  brother_open:'打开扫描会话', brother_geometry:'查询扫描范围', brother_start:'启动扫描',
  brother_read:'读取图像', brother_close:'关闭扫描会话',
  escl_post:'创建网络扫描任务', escl_read:'读取网络扫描图像',
};
export const scanPhase = (key: string) => label(PHASES, key, '未知阶段');

const SCAN_ERRORS: Labels = {
  'I/O error':'扫描通信或图像处理错误', timeout:'等待扫描仪超时', 'protocol error':'扫描协议错误',
  'scanner busy':'扫描仪忙', canceled:'扫描已取消', 'out of memory':'内存不足',
  'invalid parameters':'扫描参数无效', 'the image does not fit in memory':'图像超出设备内存，可降低分辨率后重试',
  'cannot start the scan thread':'无法启动扫描任务',
};
export const scanError = (key: string) => label(SCAN_ERRORS, key, '请查看 USB 诊断');

// Legacy web scan response bodies. Keep the protocol and status codes intact.
const SCAN_HTTP: Labels = {
  'A scan is already running':'已有扫描作业正在进行', 'No scanner connected':'未连接扫描仪',
  'The memory is in use (a print job or a download)':'正在打印或下载，请稍后再扫描',
  'Queued scan canceled':'已取消等待中的扫描', 'Scan queue full, timed out or device unavailable':'扫描未能开始：等待超时、队列已满或设备已断开',
  'The printer is busy':'打印机忙，请稍后再扫描', 'Cannot start the scan':'无法启动扫描',
  'dpi must be 150, 300 or 600, paper a4, letter or card':'请选择支持的纸张和分辨率',
  'dpi must be 75, 150, 300 or 600, paper a4, letter or card':'请选择支持的纸张和分辨率',
  'Unauthorized':'局域网访问口令无效或未填写',
};
export const scanResponseCanceled = (body: string, status: number) => status === 503 && body.trim() === 'Queued scan canceled';
export const scanResponse = (body: string, status: number) => status === 403 && body.trim() === 'device access is not allowed'
  ? '当前设备未获扫描权限，请检查设备访问控制。'
  : label(SCAN_HTTP, body.trim(), `扫描请求失败（HTTP ${status}）`);

const TARGET_ERRORS: Labels = {
  'printer or scan job active': '当前有打印、扫描或更新任务正在进行，请稍后切换',
  'scan job active': '当前有扫描或更新任务正在进行，请稍后切换',
  'busy': '设备忙，请稍后切换',
  'host required for network mode': '请输入网络设备的 IP 地址或主机名',
  'invalid host': '主机名或 IP 格式无效（勿包含 http:// 或端口号）',
  'invalid root path': 'eSCL 路径格式无效（例如 /eSCL）',
  'localhost not allowed': '不能使用 localhost 本机回环地址',
  'disallowed ip': '不能使用本机回环、广播或组播 IP',
  'disallowed address': '不能使用受限网络地址',
  'cannot target bridge itself': '不能指向打印桥自身的局域网 IP',
  'invalid port': '端口必须在 1 到 65535 之间',
  'unknown printer driver': '不支持所选打印协议驱动',
  'https required': '该扫描仪强制要求 HTTPS（当前仅支持局域网 HTTP eSCL）',
  'not an eSCL scanner': '目标端口未返回有效的 eSCL 扫描能力（需开启 HTTP AirScan/eSCL）',
  'host resolution failed': '无法解析该主机名，请确认在同一局域网或改填 IP',
  'connection refused': '连接被拒绝，请确认设备已开启并启用对应服务端口',
  'connect timeout': '连接超时，请检查设备电源与局域网 IP',
  'connect failed': '无法连接到局域网设备',
  'failed to persist config': '设备保存配置失败',
  'Unauthorized': '局域网访问口令无效或未填写',
};
export const targetError = (key: string, fallback = '配置或连接失败，请检查参数') => (key ? label(TARGET_ERRORS, key.trim(), fallback) : '');

export function displayError(error: unknown, fallback: string): string {
  const msg = error instanceof Error ? error.message : '';
  // Low-level browser/PDF/IndexedDB exceptions are not stable or localized.
  if (msg && /[\u3400-\u9fff]/.test(msg)) return msg;
  if (error instanceof TypeError && /fetch|network|load failed/i.test(msg)) return '连接中断，请检查网络后重试';
  if (error instanceof DOMException && error.name === 'QuotaExceededError') return '浏览器存储空间不足';
  return fallback;
}
