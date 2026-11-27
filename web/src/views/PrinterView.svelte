<script lang="ts">
  import { displayError, jobName, jobUser, printerMessage, printerReason, supplyName } from '../lib/zh';
  import Printer from '@lucide/svelte/icons/printer';
  import Upload from '@lucide/svelte/icons/upload';
  import FolderOpen from '@lucide/svelte/icons/folder-open';
  import Lightbulb from '@lucide/svelte/icons/lightbulb';
  import CircleStop from '@lucide/svelte/icons/circle-stop';
  import CircleAlert from '@lucide/svelte/icons/circle-alert';
  import { device, type Job, type Supply } from '../lib/device.svelte';
  import { cancelJob, identifyPrinter, statusOk, statusText } from '../lib/ipp';
  import { formatSize, isSupported, prepareFile, saveFile } from '../lib/files.svelte';
  import { openPrint, pickFiles, toast } from '../lib/ui.svelte';

  const p = $derived(device.printer);
  const active = $derived(p?.jobs.find((j) => j.id === p.active && (j.state === 'processing' || j.state === 'pending')));
  let input: HTMLInputElement;

  const status = $derived.by(() => {
    if (device.reconnecting) return { text: '正在重连', tone: 'warn' };
    if (!device.loaded) return { text: '正在连接…', tone: '' };
    if (!p) return { text: '无法读取设备状态', tone: 'err' };
    if (!p.connected) return { text: '未连接打印机', tone: 'warn' };
    if (p.reasons.some((r) => r.endsWith('-error'))) return { text: printerMessage(p.message), tone: 'err' };
    if (device.scan?.reconnect_usb) return { text: '请重连 USB', tone: 'err' };
    if (device.scan?.state === 'scanning') return { text: '正在扫描', tone: 'busy' };
    if (p.state === 'processing') return { text: '正在打印', tone: 'busy' };
    if (p.state === 'stopped') return { text: printerMessage(p.message), tone: 'err' };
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
    completed: ['已完成', 'ok'],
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

  async function cancel(id: number) {
    try {
      const r = await cancelJob(id);
      if (!statusOk(r.status)) throw new Error(statusText(r));
      toast('正在取消：当前纸张将完成打印并退出');
    } catch (e) {
      toast(`取消失败：${displayError(e, '请重试')}`, 'error');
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
      <p class="muted">{#if device.online && p?.connected}{p.model}{p.message && printerMessage(p.message) !== status.text ? ` · ${printerMessage(p.message)}` : ''}{/if}</p>
      <div class="actions row wrap">
        <button class="btn primary" onclick={() => input.click()} disabled={!device.online || !p?.connected || device.scan?.reconnect_usb}>
          <Upload size={17} /> 上传并打印
        </button>
        <button class="btn" onclick={chooseFile} disabled={!device.online || !p?.connected || device.scan?.reconnect_usb}><FolderOpen size={17} /> 从本地文件打印</button>
        <button class="btn ghost" onclick={identify} disabled={!device.online}><Lightbulb size={17} /> 识别设备</button>
      </div>
      <input bind:this={input} type="file" accept="application/pdf,image/*" hidden onchange={upload} />
    </div>
  </section>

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
            {active.state === 'pending' ? '等待接收文档' : `第 ${active.pages + 1} 页`} · {formatSize(active.bytes)}
            已接收{active.user ? ` · 来自 ${jobUser(active.user)}` : ''}
          </p>
        </div>
        <button class="btn danger" onclick={() => cancel(active.id)}><CircleStop size={17} /> 取消打印</button>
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

  <section class="card card-pad tips">
    <h2>其他打印方式</h2>
    <p class="muted small">
      iPhone、iPad 和 Mac 可通过 AirPrint 打印，Android 可尝试系统打印服务。
      短按打印桥扫描按键可扫描一页，双击打印测试页，长按可取消作业。
    </p>
  </section>
</div>

<style>
  .grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 18px;
  }
  .hero,
  .alerts,
  .job {
    grid-column: 1 / -1;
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
  .tips {
    grid-column: 1 / -1;
  }
  .tips h2 {
    margin-bottom: 6px;
  }
  @media (max-width: 900px) {
    .grid {
      grid-template-columns: 1fr;
    }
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
