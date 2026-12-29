const states = [
  'disabled', 'start_failed', 'network_paused', 'wait_usb', 'ready', 'attaching',
  'attached', 'disconnecting', 'maintenance', 'replug', 'waiting', 'restoring',
] as const;
export type UsbIpState = (typeof states)[number];
const errors = [
  'none', 'socket', 'bind', 'listen', 'usb_host', 'usb_client', 'task', 'usb_device', 'usb_claim',
  'busid', 'no_device', 'busy', 'protocol', 'port_reset', 'handshake_timeout', 'tcp_read', 'tcp_write',
  'tcp_write_timeout', 'control_timeout', 'out_timeout', 'cancel_failed', 'usb_transfer', 'local_handback', 'memory', 'cleanup',
] as const;
export type UsbIpError = (typeof errors)[number];
export type UsbIpDenial = 'none' | 'subnet' | 'allowlist';
export type UsbIpStatus = {
  state: UsbIpState; listening: boolean; port: number; busid: string;
  supported?: boolean;
  enabled?: boolean; automatic?: boolean;
  discovery?: boolean; lastError?: UsbIpError; lastDenied?: UsbIpDenial;
};

export function parseUsbIpStatus(value: unknown): UsbIpStatus | null {
  if (!value || typeof value !== 'object') return null;
  const { state, listening, port, busid, supported, discovery, lastError, lastDenied, enabled, automatic } = value as Partial<UsbIpStatus>;
  if (state === undefined || !states.includes(state) ||
      typeof listening !== 'boolean' ||
      listening !== (state !== 'disabled' && state !== 'start_failed') ||
      typeof port !== 'number' || !Number.isInteger(port) || port < 1 || port > 65535 ||
      typeof busid !== 'string' || !/^\d{1,3}-\d{1,3}$/.test(busid)) return null;
  // Optional diagnostics must not hide usable status from older/newer firmware.
  const status: UsbIpStatus = { state, listening, port, busid };
  if (typeof supported === 'boolean') status.supported = supported;
  if (typeof enabled === 'boolean') status.enabled = enabled;
  if (typeof automatic === 'boolean') status.automatic = automatic;
  if (typeof discovery === 'boolean') status.discovery = discovery && listening;
  if (lastError && errors.includes(lastError)) status.lastError = lastError;
  if (lastDenied === 'none' || lastDenied === 'subnet' || lastDenied === 'allowlist') status.lastDenied = lastDenied;
  return status;
}

export function usbIpAddress(ip: string | undefined): string | null {
  // Only a current station address belongs in a generated shell command.
  if (!ip || !/^(?:0|[1-9]\d{0,2})(?:\.(?:0|[1-9]\d{0,2})){3}$/.test(ip)) return null;
  const octets = ip.split('.').map(Number);
  return octets[0] > 0 && octets[0] !== 127 && octets[0] < 224 && octets.every(n => n <= 255) ? ip : null;
}

// Old exclusive-mode firmware remains blocked by its existing workbench guards.
export function usbIpExclusive(status: UsbIpStatus | null): boolean {
  return !!status && status.state !== 'disabled' && status.automatic !== true;
}
