<script lang="ts">
  import Usb from '@lucide/svelte/icons/usb';
  import { device, hasUsbHost } from '../lib/device.svelte';
  import { usbIpAddress, type UsbIpState, type UsbIpError } from '../lib/usbip';

  const states: Record<UsbIpState, [label: string, tone: string, next: string]> = {
    disabled: ['未启用', '', '虚拟 USB 已关闭。可在设备设置中启用。'],
    start_failed: ['启动失败', 'err', '端口或 USB 主机初始化未完成。请先查看设备日志；电脑端重试不能修复服务启动失败。'],
    network_paused: ['局域网连接暂不可用', 'warn', '请等待设备恢复 Wi-Fi，或退出配网模式后再连接。'],
    wait_usb: ['等待 USB 设备', 'warn', '请打开打印机电源，用 USB 线直接连接设备的 USB Host 口，不要经过 USB 集线器。'],
    ready: ['等待电脑挂载', 'ok', '设备已识别 USB 设备。请在获准的电脑上列出设备，再执行挂载。'],
    waiting: ['等待本地作业完成', 'busy', '挂载请求已进入打印／扫描队列，当前作业完成后自动交接 USB。'],
    restoring: ['正在恢复本地服务', 'busy', '电脑已断开，正在恢复本地打印和扫描，排队作业会继续执行。'],
    attaching: ['正在挂载', 'busy', '设备正在处理挂载请求，请等候，不要重复连接。'],
    attached: ['已建立透传会话', 'ok', '请在 Windows 设备管理器中核对打印机，再用原厂驱动分别验证打印和扫描。'],
    disconnecting: ['正在断开并恢复 USB', 'busy', '请等待设备重新识别 USB 设备后再挂载。'],
    maintenance: ['设备维护中', 'warn', '维护期间不接受新挂载，请等操作结束。'],
    replug: ['USB 未恢复', 'err', '断开清理未完成；若状态持续不变，请重新插拔打印机 USB 线。'],
  };
  const errors: Record<Exclude<UsbIpError, 'none'>, [string, string]> = {
    socket: ['无法创建 TCP 套接字', '请查看设备日志和可用内存。'],
    bind: ['无法绑定 USB/IP 端口', '检查 TCP 3240 是否已被占用。'],
    listen: ['无法监听 USB/IP 端口', '请查看设备日志。'],
    usb_host: ['USB 主机初始化失败', '请查看设备日志，确认没有其他模式占用 USB 主机。'],
    usb_client: ['无法注册 USB 主机客户端', '请查看设备日志和可用内存。'],
    task: ['USB/IP 服务任务启动失败', '请查看设备日志和可用内存。'],
    usb_device: ['USB 设备无法导出', '确认打印机已开机、直接接在 USB Host 口，未使用集线器。'],
    usb_claim: ['无法占用 USB 接口', '等待设备恢复后重新列出设备；仍失败时核对 USB 接线并查看日志。'],
    busid: ['总线号不匹配', '重新列出设备，使用设备列表中的总线号。'],
    no_device: ['挂载时没有可用的 USB 设备', '确认打印机已开机，等待卡片显示可以挂载。'],
    busy: ['挂载时 USB 正被占用', '等待维护或清理结束；不要重复挂载。'],
    protocol: ['收到不完整或不兼容的 USB/IP 请求', '确认客户端是 USB/IP 客户端，而不是 RAW 9100 或 IPP。'],
    port_reset: ['客户端请求端口复位，当前固件未执行', '这不是普通打印错误。若原厂驱动在挂载后无法工作，请先记录此状态并复测；当前固件不会假装完成端口复位。'],
    handshake_timeout: ['USB/IP 握手超时', '确认电脑和设备都在同一局域网，再重试列出设备。'],
    tcp_read: ['TCP 请求中断或未收完整', '检查电脑连接、Wi-Fi 信号及防火墙。'],
    tcp_write: ['无法向电脑发送 USB/IP 响应', '检查电脑客户端是否仍在运行、网络是否稳定。'],
    tcp_write_timeout: ['电脑长时间未接收 USB/IP 数据', '检查电脑客户端和 Wi-Fi；确认扫描软件未卡住，再重连。'],
    control_timeout: ['USB 控制请求超时', '检查打印机状态和 USB 线，再试原厂驱动。'],
    out_timeout: ['USB 写入超时', '检查打印机是否缺纸、卡纸或离线。'],
    cancel_failed: ['USB 请求未能正常取消', '等待设备重新枚举，恢复后再挂载。'],
    usb_transfer: ['USB 数据传输异常', '检查线材和设备状态，用原厂驱动复测。'],
    local_handback: ['电脑空闲，USB 已交回本地队列', '检测到本地打印/扫描在排队，且电脑 30 秒没有 USB 请求；本地作业继续执行，重新挂载即可交回电脑。'],
    memory: ['USB/IP 传输内存不足', '等待其他工作完成后再试，仍失败时查看设备日志。'],
    cleanup: ['USB 清理或重新上电失败', '若一直未恢复，请重新插拔打印机 USB 线。'],
  };
  const live = $derived(device.online ? device.usbip : null);
  const lastError = $derived(live?.lastError && live.lastError !== 'none' ? errors[live.lastError] : null);
  const status = $derived(live ? states[live.state] : null);
  const address = $derived(live?.listening && !['disabled', 'network_paused', 'maintenance', 'disconnecting', 'waiting', 'restoring'].includes(live.state)
    ? usbIpAddress(device.network?.ipv4) : null);
  const aclMissing = $derived(device.access && ((live?.automatic !== true && !device.access.enabled) || (device.access.enabled && device.access.count === 0)));
  const canAttach = $derived(live?.state === 'ready' && address && !aclMissing);
</script>

{#if hasUsbHost(device)}
<section class="card card-pad usbip" id="usbip" aria-labelledby="usbip-heading">
  <div class="row wrap">
    <div class="row grow"><Usb size={20} aria-hidden="true" /><h2 id="usbip-heading">虚拟 USB（USB/IP）</h2></div>
    <span class="pill {status?.[1] ?? ''}" role="status">{status?.[0] ?? (!device.online
      ? device.loaded ? '状态暂不可用' : '正在读取状态…' : '固件未报告状态')}</span>
  </div>
  {#if live}
    <dl class="facts small">
      <div><dt>服务端口</dt><dd><code>TCP {live.port}</code> · {live.listening ? '已监听' : '未监听'}</dd></div>
      {#if address}
        <div><dt>局域网地址</dt><dd><code>{address}:{live.port}</code></dd></div>
        <div><dt>设备总线号</dt><dd><code>{live.busid}</code></dd></div>
      {/if}
    </dl>
    <p class="small">{status?.[2]}</p>
    {#if lastError || (live.lastDenied && live.lastDenied !== 'none')}
      <div class="diagnosis small">
        {#if lastError}<p><strong>{live.lastError === 'local_handback' ? '最近事件' : '最近故障'}：{lastError[0]}</strong>。{lastError[1]}</p>{/if}
        {#if live.lastDenied === 'subnet'}
          <p><strong>最近拒绝：不在允许的 IPv4 子网</strong>。电脑应连接设备所在的局域网，而不是配网热点或访客网络。</p>
        {:else if live.lastDenied === 'allowlist'}
          <p><strong>最近拒绝：白名单未放行</strong>。检查这台电脑的同一条规则是否同时允许打印和扫描。</p>
        {/if}
        <p class="muted">这是这台设备的历史记录，不一定来自当前电脑；成功建立新会话或重启后清除。</p>
      </div>
    {/if}
    {#if live.listening && live.state !== 'disabled'}
      {#if live.discovery !== undefined}
        <p class="small"><strong>局域网发现：</strong>{live.discovery
          ? live.state === 'network_paused' ? '等待网络恢复' : '已注册，可用 OnePrint 发现助手按名称查找'
          : '公告未注册，请使用下方地址手动连接'}。发现不等于授权。</p>
      {/if}
      {#if aclMissing}
        <p class="small warn">{device.access?.enabled ? '白名单还没有规则' : '白名单未启用'}，电脑无法挂载。请在设备设置中配置。</p>
      {/if}
      <details>
        <summary>Windows 连接与断开</summary>
        <ol class="small">
          <li>安装适合电脑架构的签名版 <a href="https://github.com/vadimgrn/usbip-win2/releases" target="_blank" rel="noreferrer">usbip-win2</a>，不必关闭驱动签名保护。</li>
          <li>电脑和设备必须在同一 IPv4 子网。白名单启用时，同一条 IP 或 MAC 规则须同时允许打印和扫描，可在设备设置中修改。</li>
          {#if live.discovery}
            <li>可在电脑上运行仓库的 <code>python tools/oneprint_usbip.py</code>，搜索并选择设备，无需手输 IP。首次需安装依赖 <code>python -m pip install zeroconf</code>。</li>
          {/if}
          <li>手动连接时，先列出设备，确认列表里有总线号 <code>{live.busid}</code>，再挂载。
            {#if canAttach && address}
              <pre><code>usbip.exe list -r {address}</code></pre>
              <pre><code>usbip.exe attach -r {address} -b {live.busid}</code></pre>
              <p class="muted">点击命令文字可选中后复制。</p>
            {:else}
              <p class="muted">待界面显示「等待电脑挂载」、取得局域网地址且满足访问规则后，这里会显示连接命令。</p>
            {/if}
          </li>
          <li>用完请在挂载的电脑上解除连接：<code>usbip.exe detach -p &lt;本机端口号&gt;</code>。用挂载成功时显示的本机端口号，不是 <code>{live.port}</code>。</li>
        </ol>
      </details>
    {/if}
    {#if live.automatic}
      <p class="small">默认开启，按连接自动交接。电脑挂载会等待本地作业结束；电脑空闲且本地有作业排队时，30 秒后自动收回 USB。断开后自动恢复 AirPrint、9100 和网页扫描。<a href="#/settings">管理开关</a></p>
      <p class="muted small">电脑持续有 USB 请求时会保持挂载；本地 USB 作业最多等待 90 秒。原厂驱动可能持续占用连接，需在电脑解除挂载或自动收回后才能恢复本地服务。一次支持一台电脑。</p>
    {:else if live.state !== 'disabled'}
      <p class="muted small">一次只供一台电脑使用。同一台 USB 打印机不能同时用于网页打印／扫描、AirPrint 或 RAW 9100；另行配置的网络打印或扫描目标不受影响。不要把 USB/IP 端口转发到公网。</p>
    {/if}
  {:else if device.online}
    <p class="muted small">当前固件未提供 USB/IP 状态，无法确认 TCP 3240 是否监听。更新支持此状态的固件后可在这里查看。</p>
  {:else}
    <p class="muted small">恢复与设备的连接后，才会显示当前地址和挂载状态。</p>
  {/if}
</section>
{/if}

<style>
  .usbip { grid-column: 1 / -1; display: grid; gap: 10px; }
  h2, p { margin: 0; }
  .diagnosis { border-inline-start: 3px solid var(--accent); padding-inline-start: 10px; display: grid; gap: 4px; }
  .facts { display: flex; flex-wrap: wrap; gap: 8px 20px; margin: 0; }
  .facts > div { display: flex; flex-wrap: wrap; gap: 2px 8px; }
  dt { color: var(--muted); }
  dd { margin: 0; }
  code { overflow-wrap: anywhere; }
  summary { cursor: pointer; padding-block: 10px; color: var(--accent); }
  ol { margin: 0 0 4px; padding-inline-start: 20px; }
  li + li { margin-top: 8px; }
  pre { margin: 5px 0; padding: 7px 9px; border-radius: var(--radius-sm); background: var(--surface-3); white-space: pre-wrap; user-select: all; }
</style>
