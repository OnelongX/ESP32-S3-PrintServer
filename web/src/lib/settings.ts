const messages: Record<string, string> = {
  admin_required: '请先在设备设置中登录管理员账户。',
  admin_password_invalid: '管理员密码不正确。',
  admin_throttled: '请求过于频繁，请等待几秒再试。',
  admin_password_format: '密码需要 16–63 个可打印 ASCII 字符。',
  invalid_network: '请检查名称格式、IP、掩码和网关。静态 IP 必须与网关同网段，且不能与网关或配网地址相同。',
  access_setup_only: '请连接设备配网热点后修改白名单。',
  invalid_access: '请检查是否有重复或无效的 IP / MAC。每台设备需填写名称，并至少选择一种权限；开启时至少添加一台设备。',
  busy: '设备正在工作或更新固件，请空闲后再保存。',
  save_failed: '设备未能保存设置，请稍后重试。',
  network_unavailable: '暂时无法读取网络配置，请稍后重试。',
  bad_signature: '驱动包签名校验失败，请使用官方签名的 OPD1 文件。',
  invalid_pack: '驱动包格式无效或包含不受支持的引擎参数。',
  invalid_pack_size: '驱动包大小超出限制。',
  stale_version: '驱动包版本不高于当前已安装版本。',
  not_ready: '驱动包服务尚未就绪，请稍后重试。',
  activate_failed: '驱动包已写入但激活失败，请检查日志。',
};

export class SettingsError extends Error {
  status: number;
  constructor(message: string, status = 0) {
    super(message);
    this.status = status;
  }
}

// A 503 on a QR lookup means the device did not accept it. Never replay
// an upload, feedback, setting change or a POST with a lost response.
export async function requestSettings<T>(url: string, init: RequestInit = {}): Promise<T> {
  const reading = !init.method || init.method.toUpperCase() === 'GET';
  const qrLookup = url === '/api/settings/cloud' && init.method === 'POST' &&
    typeof init.body === 'string' && /^[^\n]+\nsupport:(invite|read:[a-f0-9]{32})$/.test(init.body);
  const attempts = reading || qrLookup ? 3 : 1;
  for (let attempt = 0; attempt < attempts; attempt++) {
    try {
      const response = await fetch(url, { ...init, cache: 'no-store', signal: AbortSignal.timeout(8000) });
      const data = await response.json().catch(() => null);
      if (!response.ok) {
        throw new SettingsError(messages[data?.error] ?? (
          response.status === 503 ? '设备正在同步或维护，请稍后重试。'
          : response.status === 401 || response.status === 403 ? '管理授权已失效，请重新登录后再试。'
          : `设备返回错误（HTTP ${response.status}），请稍后重试。`
        ), response.status);
      }
      if (!data || typeof data !== 'object') throw new Error('Invalid settings response');
      return data as T;
    } catch (error) {
      const failure = error instanceof SettingsError ? error : new SettingsError(reading
        ? '读取设置时连接中断或超时，请确认设备在线后重试。'
        : '保存响应中断或超时，保存结果未知。请重新读取设置确认后再操作。');
      const temporary = failure.status === 0 || [408, 429, 502, 503, 504].includes(failure.status);
      if (!(reading ? temporary : qrLookup && failure.status === 503) || attempt === attempts - 1) throw failure;
    }
    const delay = qrLookup ? (attempt === 0 ? 150 : 450) : (attempt + 1) * 750;
    await new Promise(resolve => setTimeout(resolve, delay));
  }
  throw new Error('Settings request exhausted');
}
