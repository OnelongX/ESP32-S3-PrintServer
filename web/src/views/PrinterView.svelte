<script lang="ts">
  import { usbIpExclusive } from '../lib/usbip';
  import { onMount } from 'svelte';
  import { fetchCupsOffer, type CupsOffer } from '../lib/cups';
  import PrinterQueues from '../components/PrinterQueues.svelte';
  import UsbIpCard from '../components/UsbIpCard.svelte';
  import { displayError, jobName, jobUser, printerMessage, printerReason, supplyName, targetError } from '../lib/zh';
  import Printer from '@lucide/svelte/icons/printer';
  import Upload from '@lucide/svelte/icons/upload';
  import FolderOpen from '@lucide/svelte/icons/folder-open';
  import Lightbulb from '@lucide/svelte/icons/lightbulb';
  import CircleStop from '@lucide/svelte/icons/circle-stop';
  import CircleAlert from '@lucide/svelte/icons/circle-alert';
  import PlugZap from '@lucide/svelte/icons/plug-zap';
  import { device, type Job, type Supply } from '../lib/device.svelte';
  import { cancelJob, identifyPrinter, statusOk, statusText } from '../lib/ipp';
  import { formatSize, isSupported, prepareFile, saveFile } from '../lib/files.svelte';
  import {
    DEFAULT_TARGET_DRIVERS,
    PRINTER_FW_MODELS,
    printerFwMessage,
    printerFwDeliveryLabel,
    deletePrinterFw,
    driverLabel,
    fetchPrinterFwStatus,
    fetchTargetConfig,
    saveTargetConfig,
    setPrinterFwAuto,
    retryPrinterFwDownload,
    requestPrinterFwEnrollment,
    testTargetConnection,
    uploadPrinterFw,
    validateNetTarget,
    type PrinterFwStatus,
    type TargetDriver,
  } from '../lib/target';
  import { openPrint, pickFiles, toast } from '../lib/ui.svelte';

  type UsbStatus = { connected: false } | {
    connected: true; model: string; vid: number; pid: number; driver: string; scan: boolean;
  };
  let usb = $state<UsbStatus | null>(null);
  let cupsOffer = $state<CupsOffer | null>(null);
  const p = $derived(device.printer);
  const t = $derived(device.target);
  const usbIpMode = $derived(device.online && usbIpExclusive(device.usbip));
  const active = $derived(p?.jobs.find((j) => j.id === p.active && (j.state === 'processing' || j.state === 'pending')));
  let input: HTMLInputElement;

  let drivers = $state<TargetDriver[]>(DEFAULT_TARGET_DRIVERS);
  let formMode = $state<'usb' | 'net'>('usb');
  let formHost = $state('');
  let formPort = $state(9100);
  let formDriver = $state('generic-pcl5e');
  let dirty = $state(false);
  let savingTarget = $state(false);
  let probingTarget = $state(false);
  let targetHint = $state<{ tone: 'ok' | 'err' | ''; text: string } | null>(null);
  let fwInput = $state<HTMLInputElement>();
  let fwStatus = $state<PrinterFwStatus | null>(null);
  let fwBusy = $state(false);
  let fwUploadError = $state('');
  let enrollmentId = $state('');
  let fwPid = $state(0);
  const fwAttached = $derived(!!fwStatus?.connected_vid);
  const fwDetectedPid = $derived(fwStatus?.connected_vid === 0x03f0
    ? PRINTER_FW_MODELS.find((m) => m.pid === fwStatus?.connected_pid)?.pid || 0 : 0);
  const fwTargetPid = $derived(fwAttached ? fwDetectedPid : fwPid);
  // RAW 9100 always targets the USB attachment, not the selected AirPrint target or firmware cache.
  const hp1020Attached = $derived(fwStatus?.connected_vid === 0x03f0 && fwStatus?.connected_pid === 0x2b17);
  let fwPickedPid = 0;
  let fwReadPending = false;
  let fwRevision = 0;

  onMount(() => {
    void fetchTargetConfig()
      .then((cfg) => {
        if (cfg.drivers?.length) drivers = cfg.drivers;
        device.target = {
          mode: cfg.mode,
          host: cfg.host,
          port: cfg.port,
          driver: cfg.driver,
          probe: cfg.probe,
          error: cfg.error,
        };
        if (!dirty) {
          formMode = cfg.mode;
          formHost = cfg.host;
          formPort = cfg.port || 9100;
          formDriver = cfg.driver || 'generic-pcl5e';
        }
      })
      .catch(() => {});
    let stopped = false;
    const pollFw = async () => {
      if (fwBusy || fwReadPending) return;
      fwReadPending = true;
      const revision = fwRevision;
      try {
        const fw = await fetchPrinterFwStatus();
        if (!stopped && revision === fwRevision) fwStatus = fw;
      } catch { /* Manual refresh reports errors; background polling stays quiet. */ }
      finally { fwReadPending = false; }
    };
    let usbPending = false;
    const pollUsb = async () => {
      if (usbPending) return;
      usbPending = true;
      try {
        const res = await fetch('/api/usb-printer', { cache: 'no-store', signal: AbortSignal.timeout(2500) });
        if (!res.ok) throw new Error();
        const value: UsbStatus = await res.json();
        if (!stopped) usb = value;
        const offer = value.connected ? await fetchCupsOffer(AbortSignal.timeout(2500)).catch(() => null) : null;
        if (!stopped) cupsOffer = offer;
      } catch {
        // Never keep displaying a match after losing the device connection.
        if (!stopped) { usb = null; cupsOffer = null; }
      } finally { usbPending = false; }
    };
    void pollFw();
    void pollUsb();
    const timer = setInterval(() => { void pollFw(); void pollUsb(); }, 2000);
    return () => { stopped = true; clearInterval(timer); };
  });

  $effect(() => {
    if (t && !dirty) {
      formMode = t.mode;
      formHost = t.host;
      formPort = t.port || 9100;
      formDriver = t.driver || 'generic-pcl5e';
    }
  });

  const status = $derived.by(() => {
    const isNet = t?.mode === 'net';
    const scanIsUsb = (device.scan_target?.mode ?? 'usb') === 'usb';
    if (device.reconnecting) return { text: '正在重连', tone: 'warn' };
    if (!device.loaded) return { text: '正在连接…', tone: '' };
    if (usbIpMode && !isNet) return { text: 'USB/IP 独占模式', tone: '' };
    if (!p) return { text: '无法读取设备状态', tone: 'err' };
    if (!p.connected) return { text: '未连接打印机', tone: 'warn' };
    if (p.reasons.some((r) => r.endsWith('-error'))) return { text: printerMessage(p.message), tone: 'err' };
    if (!isNet && scanIsUsb && device.scan?.reconnect_usb) return { text: '请重连 USB', tone: 'err' };
    if (!isNet && scanIsUsb && device.scan?.state === 'scanning') return { text: '正在扫描', tone: 'busy' };
    if (!isNet && ((fwStatus?.connected_vid === 0x03f0 && fwStatus.usb_needs_fw) || p.message === 'Printer firmware initialization pending'))
      return { text: '正在初始化 / 等待固件就绪', tone: 'warn' };
    if (p.state === 'processing') return { text: '正在打印', tone: 'busy' };
    if (p.state === 'stopped') return { text: printerMessage(p.message), tone: 'err' };
    if (isNet && t?.probe === 'failed') return { text: '网络未通（可重试）', tone: 'warn' };
    return { text: '就绪', tone: 'ok' };
  });

  function inkColor(s: Supply): string {
    const cs = s.color.match(/#[0-9a-f]{6}/gi) || ['#888'];
    return cs.length > 1 ? `linear-gradient(90deg, ${cs.join(', ')})` : cs[0];
  }

  const STATE: Record<Job['state'], [string, string]> = {
    pending: ['等待中', 'busy'],
    held: ['已暂停', 'warn'],
    processing: ['正在打印', 'busy'],
    completed: ['已发送 · 未确认出纸', 'ok'],
    canceled: ['已取消', ''],
    aborted: ['失败', 'err'],
  };

  // the device's clock is set over the network; without it, no time
  function ago(t: number): string {
    if (t < 1.6e9) return '';
    const s = Math.max(0, Date.now() / 1000 - t);
    if (s < 60) return '刚刚';
    if (s < 3600) return `${Math.round(s / 60)} 分钟前`;
    if (s < 86400) return `${Math.round(s / 3600)} 小时前`;
    return `${Math.round(s / 86400)} 天前`;
  }

  async function chooseFile() {
    const [f] = await pickFiles('选择要打印的文件', false);
    if (f) openPrint(f);
  }

  async function upload(e: Event) {
    const list = (e.target as HTMLInputElement).files;
    const file = list?.[0];
    (e.target as HTMLInputElement).value = '';
    if (!file) return;
    if (!isSupported(file.type, file.name)) return toast('请选择 PDF 或图片', 'error');
    try {
      const f = await prepareFile({ name: file.name, blob: file, source: 'upload' });
      // Don't make printer access depend on the availability of browser storage.
      void saveFile(f).catch((err) => {
        toast(`未保存到本地文件：${displayError(err, '浏览器存储不可用')}。仍可打印。`);
      });
      openPrint(f);
    } catch (err) {
      toast(`无法打开「${file.name}」：${displayError(err, '无法读取文件')}`, 'error');
    }
  }

  async function identify() {
    try {
      const r = await identifyPrinter();
      if (!statusOk(r.status)) throw new Error(statusText(r));
      toast('打印桥指示灯正在闪蓝光', 'ok');
    } catch (e) {
      toast(`识别失败：${displayError(e, '请检查连接')}`, 'error');
    }
  }

  async function cancel(id: number, queue = 0) {
    try {
      const r = await cancelJob(id, queue);
      if (!statusOk(r.status)) throw new Error(statusText(r));
      toast('正在取消：当前纸张将完成打印并退出');
    } catch (e) {
      toast(`取消失败：${displayError(e, '请重试')}`, 'error');
    }
  }

  function pickMode(mode: 'usb' | 'net') {
    formMode = mode;
    dirty = true;
    targetHint = null;
  }

  function formatTargetError(e: unknown, fallback: string): string {
    const raw = e instanceof Error ? e.message : '';
    const fb = displayError(e, fallback);
    return raw ? targetError(raw, fb) || fb : fb;
  }

  async function probeNet() {
    const port = Number(formPort) || 0;
    const err = validateNetTarget(formHost, port);
    if (err) {
      targetHint = { tone: 'err', text: err };
      return toast(err, 'error');
    }
    probingTarget = true;
    targetHint = { tone: '', text: '正在探测 TCP 9100 端口…' };
    try {
      const res = await testTargetConnection(formHost.trim(), port);
      if (res.ok) {
        const knownDrv =
          !!res.detected_driver &&
          (drivers.some((d) => d.id === res.detected_driver) ||
            DEFAULT_TARGET_DRIVERS.some((d) => d.id === res.detected_driver));
        if (knownDrv && res.detected_driver) {
          formDriver = res.detected_driver;
          dirty = true;
          const mdl = res.detected_model ? `${res.detected_model} → ` : '';
          targetHint = {
            tone: 'ok',
            text: `连通正常（${res.host}:${res.port}）· 已自动匹配 ${mdl}${driverLabel(res.detected_driver)}，请点击「保存并应用」`,
          };
          toast(`已识别：${res.detected_model || driverLabel(res.detected_driver)}`, 'ok');
        } else if (res.detected_model) {
          targetHint = { tone: 'ok', text: `连通正常（${res.host}:${res.port}）· 已识别型号：${res.detected_model}` };
          toast(`连通正常：${res.detected_model}`, 'ok');
        } else {
          targetHint = { tone: 'ok', text: `连通正常（${res.host}:${res.port}）` };
          toast(`连通正常：${res.host}:${res.port}`, 'ok');
        }
      } else {
        const msg = targetError(res.error || 'connect failed');
        targetHint = { tone: 'err', text: msg };
        toast(msg, 'error');
      }
    } catch (e) {
      const msg = formatTargetError(e, '连接测试失败');
      targetHint = { tone: 'err', text: msg };
      toast(msg, 'error');
    } finally {
      probingTarget = false;
    }
  }

  async function saveTarget() {
    const port = formMode === 'net' ? Number(formPort) || 0 : Number(formPort) || 9100;
    if (formMode === 'net') {
      const err = validateNetTarget(formHost, port);
      if (err) {
        targetHint = { tone: 'err', text: err };
        return toast(err, 'error');
      }
    }
    savingTarget = true;
    try {
      const saved = await saveTargetConfig({
        mode: formMode,
        host: formMode === 'net' ? formHost.trim() : formHost.trim(),
        port,
        driver: formDriver,
      });
      device.target = saved;
      dirty = false;
      if (saved.mode === 'usb') {
        targetHint = { tone: 'ok', text: '已切换为 USB 直连模式' };
        toast('已切换为 USB 直连（默认）', 'ok');
      } else if (saved.probe === 'ok') {
        targetHint = { tone: 'ok', text: `已生效并连通：${saved.host}:${saved.port}` };
        toast(`网络打印已生效（${saved.host}:${saved.port}）`, 'ok');
      } else {
        const warn = targetError(saved.error || 'connect failed');
        targetHint = { tone: 'err', text: `已保存配置，但当前探测未通：${warn}` };
        toast(`配置已保存，但暂未连上：${warn}`);
      }
    } catch (e) {
      const msg = formatTargetError(e, '保存配置失败');
      targetHint = { tone: 'err', text: msg };
      toast(msg, 'error');
    } finally {
      savingTarget = false;
    }
  }

  async function refreshFw() {
    if (fwReadPending) return;
    fwRevision++;
    fwBusy = true;
    try {
      fwStatus = await fetchPrinterFwStatus();
    } catch (err) {
      toast(`固件状态读取失败：${displayError(err, '请稍后重试')}`, 'error');
    } finally {
      fwBusy = false;
    }
  }

  async function onFwFile(e: Event) {
    const file = (e.target as HTMLInputElement).files?.[0];
    (e.target as HTMLInputElement).value = '';
    const pid = fwPickedPid || fwTargetPid;
    fwPickedPid = 0;
    if (!file || !pid || fwBusy) return;
    fwUploadError = '';
    fwRevision++;
    fwBusy = true;
    try {
      fwStatus = await uploadPrinterFw(file, pid);
      toast('固件已保存，USB 下发进度见状态栏', 'ok');
    } catch (err) {
      fwUploadError = displayError(err, '请检查文件或设备状态');
    } finally {
      fwBusy = false;
    }
  }

  async function setFwAuto(enabled: boolean) {
    if (fwBusy || !fwStatus) return;
    fwRevision++;
    fwBusy = true;
    try {
      fwStatus = await setPrinterFwAuto(enabled);
      toast(enabled ? '已开启在线匹配（默认不自动刷 ESP32 OTA）' : '已关闭在线匹配；已有本地缓存仍可使用', 'ok');
    } catch (err) {
      toast(`在线固件设置失败：${displayError(err, '请稍后重试')}`, 'error');
    } finally { fwBusy = false; }
  }

  async function showEnrollment() {
    if (fwBusy) return;
    fwBusy = true;
    try {
      enrollmentId = await requestPrinterFwEnrollment();
    } catch (err) {
      toast(displayError(err, '无法获取设备登记码'), 'error');
    } finally { fwBusy = false; }
  }

  async function retryFwDownload() {
    if (fwBusy || !fwStatus?.download_enabled) return;
    fwRevision++;
    fwBusy = true;
    try {
      fwStatus = await retryPrinterFwDownload();
      toast('已请求重新匹配当前 USB 打印机', 'ok');
    } catch (err) {
      toast(`在线匹配失败：${displayError(err, '请稍后重试')}`, 'error');
    } finally { fwBusy = false; }
  }

  async function clearFw() {
    fwRevision++;
    fwBusy = true;
    try {
      fwStatus = await deletePrinterFw();
      toast('已清空冷启动固件槽', 'ok');
    } catch (err) {
      toast(`清除失败：${displayError(err, '请重试')}`, 'error');
    } finally {
      fwBusy = false;
    }
  }
</script>

<div class="grid">
  <section class="card hero">
    <div class="art"><Printer size={40} strokeWidth={1.5} /></div>
    <div class="grow">
      <div class="row wrap">
        <h1 class="ellipsis">{p?.name || '打印机'}</h1>
        <span class="pill {status.tone}"><span class="dot"></span>{status.text}</span>
      </div>
      <p class="muted">{#if device.online && p?.connected}{p.model}{t?.mode === 'net' ? ` · 网络 ${t.host}:${t.port}` : ''}{p.message && printerMessage(p.message) !== status.text ? ` · ${printerMessage(p.message)}` : ''}{/if}</p>
      <div class="actions row wrap">
        <button class="btn primary" onclick={() => input.click()} disabled={!device.online}>
          <Upload size={17} /> 上传并打印
        </button>
        <button class="btn" onclick={chooseFile} disabled={!device.online}><FolderOpen size={17} /> 从本地文件打印</button>
        <button class="btn ghost" onclick={identify} disabled={!device.online}><Lightbulb size={17} /> 闪灯定位</button>
      </div>
      <input bind:this={input} type="file" accept="application/pdf,image/*" hidden onchange={upload} />
    </div>
  </section>

  <UsbIpCard />

  {#if usb && device.online && !usbIpMode && t?.mode !== 'net'}
    <section class="card card-pad">
      <div class="row wrap">
        <h2 class="grow">USB 自动识别</h2>
        <span class="pill {usb.connected ? usb.driver || cupsOffer ? 'ok' : 'warn' : ''}">
          {usb.connected ? cupsOffer?.reason === 'mismatch' ? '本地驱动错配 · 可在线转换' : cupsOffer ? '可在线转换' : usb.driver ? '已匹配本地驱动' : '已连接 · 未匹配驱动' : '等待连接'}
        </span>
      </div>
      {#if usb.connected}
        <p>{usb.model || 'USB 打印机'} · {usb.vid.toString(16).padStart(4, '0')}:{usb.pid.toString(16).padStart(4, '0')}</p>
        {#if cupsOffer}
          <p class="muted small">{cupsOffer.reason === 'mismatch' ? '本地驱动与已核对的打印协议不符。' : ''}从工作台上传文件，确认后由服务器临时转换。扫描：{usb.scan ? '可用' : '未匹配扫描驱动'}。</p>
        {:else if usb.driver}
          <p class="muted small">打印：{driverLabel(usb.driver)} · 扫描：{usb.scan ? '可用' : '未匹配扫描驱动'}</p>
        {:else}
          <p class="muted small">当前无可用的本地或在线转换驱动。配置好的电脑驱动仍可尝试 RAW 9100。扫描：{usb.scan ? '可用' : '未匹配扫描驱动'}。</p>
        {/if}
      {:else}
        <p class="muted small">接入打印桥的 USB Host 接口并打开打印机电源即可自动识别，无需授权或手选。</p>
      {/if}
    </section>
  {/if}

  {#if p && p.reasons.length}
    <section class="card card-pad alerts">
      {#each p.reasons as r}
        <div class="row">
          <CircleAlert size={18} class={r.endsWith('-error') ? 'err' : 'warn'} />
          <span>{printerReason(r)}</span>
        </div>
      {/each}
    </section>
  {/if}

  {#if active}
    <section class="card card-pad job">
      <div class="row">
        <div class="grow">
          <h2 class="ellipsis">{jobName(active.name)}</h2>
          <p class="muted small">
            {active.state === 'pending' ? (active.reason === 'resources-are-not-ready' ? '已排队，等待设备空闲' : '等待接收文档') : `第 ${active.pages + 1} 页`} · {formatSize(active.bytes)}
            已接收{active.user ? ` · 来自 ${jobUser(active.user)}` : ''}
          </p>
        </div>
        <button class="btn danger" onclick={() => cancel(active.id, active.queue)}><CircleStop size={17} /> 取消打印</button>
      </div>
      <div class="bar indeterminate"><div></div></div>
    </section>
  {/if}

  <section class="card card-pad">
    <h2>耗材</h2>
    {#if p?.supplies.length}
      <div class="inks">
        {#each p.supplies as s}
          <div class="ink">
            <div class="row"><span class="grow">{supplyName(s.name)}</span><b>{s.level >= 0 ? s.level + '%' : '未知'}</b></div>
            <div class="bar">
              <div style:width={(s.level >= 0 ? s.level : 0) + '%'} style:background={inkColor(s)}></div>
            </div>
          </div>
        {/each}
      </div>
      <p class="muted small">加注过的墨盒可能显示为「未知」。</p>
    {:else}
      <p class="muted">{p?.connected ? '打印机尚未报告耗材余量。' : '未连接打印机。'}</p>
    {/if}
  </section>

  <section class="card card-pad">
    <h2>最近的打印作业</h2>
    {#if p?.jobs.length}
      <ul class="jobs">
        {#each p.jobs as j (j.id)}
          {@const [label, tone] = STATE[j.state] || ['未知状态', '']}
          <li class="row">
            <div class="grow">
              <div class="ellipsis">{jobName(j.name)}</div>
              <div class="muted small">
                {[`${j.pages} 页`, ago(j.time), jobUser(j.user)].filter(Boolean).join(' · ')}
              </div>
            </div>
            <span class="pill {tone}">{label}</span>
          </li>
        {/each}
      </ul>
    {:else}
      <p class="muted">打印桥本次启动后暂无打印作业。</p>
    {/if}
  </section>

  <PrinterQueues />

  <section class="card card-pad target">
    <div class="row wrap">
      <div class="row grow">
        <PlugZap size={18} />
        <h2>默认打印机（AirPrint）</h2>
      </div>
      {#if t}
        <span class="pill {t.mode === 'usb' ? 'ok' : t.probe === 'ok' ? 'ok' : t.probe === 'failed' ? 'warn' : ''}">
          {t.mode === 'usb' ? '当前：USB 直连' : `当前：网络 ${t.host}:${t.port}`}
        </span>
      {/if}
    </div>
    <div class="seg target-seg" role="group" aria-label="默认打印机连接方式">
      <button type="button" class:on={formMode === 'usb'} onclick={() => pickMode('usb')}>USB 直连（默认）</button>
      <button type="button" class:on={formMode === 'net'} onclick={() => pickMode('net')}>网络打印机（TCP 9100）</button>
    </div>

    {#if formMode === 'net'}
      <div class="target-fields">
        <label class="field">
          <span class="label">打印机 IP / 主机名</span>
          <input
            class="input"
            type="text"
            placeholder="例如 192.168.1.50 或 printer.local"
            bind:value={formHost}
            oninput={() => (dirty = true)}
          />
        </label>
        <label class="field">
          <span class="label">TCP 端口</span>
          <input
            class="input"
            type="number"
            min="1"
            max="65535"
            bind:value={formPort}
            oninput={() => (dirty = true)}
          />
        </label>
        <label class="field">
          <span class="label">打印语言 / 驱动</span>
          <select class="input" bind:value={formDriver} onchange={() => (dirty = true)}>
            {#each drivers as d (d.id)}
              <option value={d.id}>{driverLabel(d.id, d.model)}</option>
            {/each}
          </select>
        </label>
      </div>
      <div class="row wrap">
        <button type="button" class="btn" onclick={probeNet} disabled={probingTarget || savingTarget}>
          {probingTarget ? '正在测试…' : '测试连接'}
        </button>
        <button type="button" class="btn primary" onclick={saveTarget} disabled={savingTarget || probingTarget}>
          {savingTarget ? '保存中…' : '保存并生效'}
        </button>
      </div>
      <p class="muted small">
        适用于自带网口或老 Wi-Fi、监听 RAW 9100 端口的打印机；开启后即可通过 iPhone AirPrint、Android 系统打印或本工作台无线打印（网络打印与 USB 扫描 / 网络扫描互不冲突，可同时使用）。
      </p>
    {:else}
      <p class="muted small">{usbIpMode ? '当前 USB 由虚拟 USB 独占，不能提供本地 AirPrint。可改用独立的网络打印机。' : '默认自动识别插入开发板 USB OTG 接口的打印机与扫描仪；无需任何额外配置。'}</p>
      {#if dirty || t?.mode === 'net'}
        <div class="row wrap">
          <button type="button" class="btn primary" onclick={saveTarget} disabled={savingTarget}>
            {savingTarget ? '保存中…' : '保存并切换为 USB'}
          </button>
        </div>
      {/if}
    {/if}

    {#if targetHint}
      <p class="small {targetHint.tone === 'err' ? 'err' : targetHint.tone === 'ok' ? 'ok-note' : 'muted'}">{targetHint.text}</p>
    {/if}
  </section>

  {#if hp1020Attached && !usbIpMode}
    <section class="card card-pad tips" aria-labelledby="windows-raw-setup">
      <h2 id="windows-raw-setup">Windows 打印设置（RAW 9100）</h2>
      <p class="small">当前 USB 打印机：<strong>HP LaserJet 1020</strong>。9100 只透传电脑生成的打印数据，不使用网页打印的内置编码器。</p>
      <ol class="small">
        <li>在 Windows 添加标准 TCP/IP 端口，地址填写 OnePrint 的 IP{#if device.network?.ipv4 && device.network.ipv4 !== '0.0.0.0'}：<code>{device.network.ipv4}</code>{/if}。</li>
        <li>选择 RAW、端口 9100，关闭 SNMP 状态查询。若当前固件关闭了 RAW 9100，此方式不可用。</li>
        <li>在「打印机属性 → 高级 → 驱动程序」选择 HP LaserJet 1020 专用驱动，不选通用 PCL / PS 驱动，再打印一张 Windows 测试页。</li>
      </ol>
      <p class="small"><a href="https://support.hp.com/cn-zh/drivers/hp-laserjet-1020-printer-series/439428" target="_blank" rel="noreferrer">惠普中国官方驱动下载</a> · 请在 HP 页面选择对应的 Windows 版本。</p>
      <p class="muted small">网页能打但电脑出白纸时，先核对 Windows 队列驱动。冷启动固件不等于 Windows 驱动；若已用专用驱动仍出白纸，请核对端口和设备日志。</p>
    </section>
  {/if}

  {#if fwStatus}
    <section class="card card-pad target">
      <div class="row wrap">
        <h2 class="grow">冷启动打印机固件槽（HP 1018 / 1020）</h2>
        <span class="pill {fwStatus.eligible && !usbIpMode ? 'ok' : ''}">{usbIpMode || !fwStatus.supported ? '不可用' : fwStatus.busy ? '设备正忙' : fwStatus.stored ? `已缓存 · ${formatSize(fwStatus.size)}` : '未上传'}</span>
      </div>
      {#if usbIpMode}
        <p class="small" role="status">此版本将 USB 交给虚拟 USB，工作台无法向打印机下发冷启动固件。如需使用工作台打印，请安装常规 OnePrint 固件。</p>
      {:else if !fwStatus.supported}
        <p class="small err" role="status">
          {#if fwStatus.partition_size === 0}
            此设备缺少 prn_fw 分区。
          {:else if fwStatus.partition_size !== undefined}
            prn_fw 分区只有 {formatSize(fwStatus.partition_size)}，需要至少 512 KiB。
          {:else}
            此设备缺少 prn_fw 分区，或分区容量不足。
          {/if}
          网页 OTA 只更新程序。需要通过串口写入含 prn_fw 的分区表。
        </p>
        <button type="button" class="btn ghost" onclick={refreshFw} disabled={fwBusy}>刷新固件状态</button>
      {:else}
        {#if fwStatus.busy}
          <p class="small" role="status">设备正忙，缓存状态暂不可读；请稍后刷新固件状态。</p>
        {/if}
        <p class="small" role="status">USB 下发：{printerFwDeliveryLabel(fwStatus)}</p>
        {#if fwStatus.last_upload === 'failed'}
          <p class="small err" role="status">最近下发未成功：{printerFwMessage(fwStatus.last_error)}</p>
        {/if}
        {#if fwStatus.last_upload === 'sent_unconfirmed'}
          <p class="small err">若长时间未就绪，请关闭打印机电源后重新开启，等待自动下发。</p>
        {/if}
        {#if fwStatus.stored}
          <p class="small">
            已缓存 <code>{fwStatus.name}</code> · 绑定：{fwStatus.model || '未核验型号'}
            （USB {fwStatus.vid.toString(16).padStart(4, '0')}:{fwStatus.pid.toString(16).padStart(4, '0')}，
            CRC32 <code>{fwStatus.crc32}</code>，仅用于存储完整性检查）。
          </p>
          {#if fwStatus.eligible}
            <p class="small ok-note">型号及文件版本校验通过；仅向匹配且需要冷启动固件的 USB 打印机自动下发，不代表已通过实机打印验收。</p>
          {:else}
            <p class="small err" role="status">禁止自动下发：{printerFwMessage(fwStatus.blocked_reason) || '绑定状态未知，请更新设备固件并重新上传'}</p>
          {/if}
        {/if}
        <p class="muted small">
          请选择目标型号，再上传自行准备的 .dl 文件。仅接受已核验的 1018 / 1020 文件版本，按型号、大小和 SHA-256 校验；不按文件名猜测型号，哈希不等于厂商认证。
          {fwStatus.dual_slot ? '替换时先校验备用槽，再切换；只使用一份已提交缓存。' : '旧版单槽设备更换时请保持供电。'}
        </p>
        {#if fwStatus.download_enabled !== undefined}
          <div class="row wrap">
            <button type="button" class="btn ghost" onclick={() => setFwAuto(!(fwStatus?.download_enabled ?? false))} disabled={fwBusy || !fwStatus?.supported}>
              {fwStatus.download_enabled ? '关闭在线匹配' : '开启在线匹配'}
            </button>
            {#if fwStatus.device_enrollment_supported}
              <button type="button" class="btn ghost" onclick={showEnrollment} disabled={fwBusy}>获取设备登记码</button>
            {/if}
            {#if fwStatus.download_enabled && fwStatus.download_state === 'failed'}
              <button type="button" class="btn ghost" onclick={retryFwDownload} disabled={fwBusy || !!fwStatus.download_retry_after}>
                {fwStatus.download_retry_after ? `冷却 ${fwStatus.download_retry_after}s` : '重试在线匹配'}
              </button>
            {/if}
          </div>
          {#if enrollmentId}
            <label class="field">
              <span>设备登记码（交给 OnePrint 管理员按型号授权）</span>
              <input type="text" readonly value={enrollmentId} onclick={(event) => event.currentTarget.select()} />
            </label>
          {/if}
          {#if fwStatus.download_enabled}
            <p class="small" role="status">
              在线匹配：{fwStatus.download_state === 'downloading' ? '正在下载并校验' : fwStatus.download_state === 'cached' ? '已获取固件，USB 进度见上方' : fwStatus.download_state === 'failed' ? `失败：${printerFwMessage(fwStatus.download_error || '')}` : fwStatus.download_waiting ? printerFwMessage(fwStatus.download_waiting) : '已开启。获取登记码后，需由 OnePrint 管理员授权当前型号'}。
            </p>
          {:else}
            <p class="muted small">在线匹配默认关闭。开启后只请求 OnePrint 官方签名清单；已有本地缓存不受影响。</p>
          {/if}
        {/if}
        {#if fwAttached}
          <p class="small">当前 USB：{fwStatus.connected_model || p?.model || '未核验型号'}（{fwStatus.connected_vid?.toString(16).padStart(4, '0')}:{fwStatus.connected_pid?.toString(16).padStart(4, '0')}）</p>
          {#if !fwDetectedPid}<p class="small err">当前 USB 打印机不在可上传名单；如需为另一台设备准备缓存，请先断开当前打印机。</p>{/if}
        {:else}
          <label class="field">
            <span>冷启动固件目标型号</span>
            <select bind:value={fwPid} disabled={fwBusy || fwStatus.busy}>
              <option value={0}>请明确选择型号</option>
              {#each PRINTER_FW_MODELS as model}
                <option value={model.pid}>{model.model}</option>
              {/each}
            </select>
          </label>
        {/if}
        <div class="row wrap">
          <button type="button" class="btn ghost" onclick={refreshFw} disabled={fwBusy}>刷新固件状态</button>
          <button type="button" class="btn" onclick={() => { fwPickedPid = fwTargetPid; fwInput?.click(); }} disabled={fwBusy || fwStatus.busy || !fwTargetPid}>
            <Upload size={17} /> {fwBusy ? '处理中…' : fwStatus.stored ? '更换固件 (.dl)' : '上传固件 (.dl)'}
          </button>
          {#if fwStatus.stored}
            <button type="button" class="btn ghost" onclick={clearFw} disabled={fwBusy || fwStatus.busy}>清除固件槽</button>
          {/if}
        </div>
        {#if fwUploadError}<p class="small err" role="alert">固件写入失败：{fwUploadError}</p>{/if}
        <input bind:this={fwInput} type="file" accept=".dl,application/octet-stream" hidden onchange={onFwFile} />
      {/if}
    </section>
  {/if}

  {#if device.network}
    <section class="card card-pad tips">
      <h2>打印桥网络</h2>
      <p class="small">发现名称：{p?.name ?? '—'}</p>
      <p class="small">IPv4：{device.network.ipv4 || '未连接'} · {device.network.mode === 'static' ? '静态 IPv4' : '自动获取（DHCP）'}</p>
      <p class="small">局域网名称：{device.network.hostname}.local</p>
      {#if device.access}
        <p class="small">设备访问控制：{device.access.enabled ? `已开启（${device.access.count} 条地址）` : '已关闭'}</p>
      {/if}
      <p class="muted small">可在 <a href="#/settings">设备设置</a> 修改地址、名称或打印／扫描白名单。</p>
    </section>
  {/if}

  {#if !usbIpMode}
    <section class="card card-pad tips">
      <h2>其他打印方式</h2>
      <p class="muted small">
        iPhone、iPad 和 Mac 可通过 AirPrint 打印，Android 可通过系统「默认打印服务（Mopria）」打印；
        若手头打印机只带老式网口/无 AirPrint，可直接在上方切换为「网络打印机（TCP 9100）」转发。
        短按打印桥扫描按键可扫描一页，双击打印测试页，长按可取消作业。
      </p>
    </section>
  {/if}
</div>

<style>
  .grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 18px;
  }
  .hero,
  .alerts,
  .job,
  .target,
  .tips {
    grid-column: 1 / -1;
  }
  .target {
    display: grid;
    gap: 14px;
  }
  .target h2 {
    margin: 0;
  }
  .target-seg {
    justify-self: start;
  }
  .target-fields {
    display: grid;
    grid-template-columns: minmax(180px, 1.4fr) minmax(100px, 0.55fr) minmax(200px, 1.4fr);
    gap: 12px;
  }
  .ok-note {
    color: var(--ok);
  }
  .tips h2 {
    margin-bottom: 6px;
  }
  @media (max-width: 900px) {
    .grid {
      grid-template-columns: 1fr;
    }
    .target-fields {
      grid-template-columns: 1fr;
    }
  }
  .hero {
    display: flex;
    gap: 22px;
    padding: 24px;
    align-items: center;
  }
  .art {
    display: grid;
    place-items: center;
    width: 92px;
    height: 92px;
    border-radius: 24px;
    background: var(--accent-soft);
    color: var(--accent);
    flex: none;
  }
  .actions {
    margin-top: 16px;
  }
  h2 {
    margin-bottom: 12px;
  }
  .alerts {
    display: grid;
    gap: 6px;
  }
  .alerts :global(.warn) {
    color: var(--warn);
  }
  .alerts :global(.err) {
    color: var(--err);
  }
  .job h2 {
    margin: 0;
  }
  .job .bar {
    margin-top: 12px;
  }
  .indeterminate > div {
    width: 35%;
    animation: slide 1.4s ease-in-out infinite;
  }
  @keyframes slide {
    from {
      transform: translateX(-100%);
    }
    to {
      transform: translateX(300%);
    }
  }
  .inks {
    display: grid;
    gap: 14px;
    margin-bottom: 12px;
  }
  .ink .bar {
    height: 10px;
    margin-top: 6px;
    border-radius: 5px;
  }
  .ink .bar > div {
    border-radius: 5px;
  }
  .jobs {
    list-style: none;
    margin: 0;
    padding: 0;
    display: grid;
  }
  .jobs li {
    padding: 9px 0;
    border-top: 1px solid var(--border);
  }
  .jobs li:first-child {
    border-top: 0;
    padding-top: 0;
  }
  @media (max-width: 900px) {
    .hero {
      flex-direction: column;
      align-items: flex-start;
      gap: 14px;
      padding: 18px;
    }
    .art {
      width: 60px;
      height: 60px;
      border-radius: 16px;
    }
  }
</style>
