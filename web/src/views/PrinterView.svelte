<script lang="ts">
  import Printer from '@lucide/svelte/icons/printer';
  import FolderOpen from '@lucide/svelte/icons/folder-open';
  import Upload from '@lucide/svelte/icons/upload';
  import { device, mountControls } from '../lib/device.svelte';
  import { prepareFile, saveFile } from '../lib/files.svelte';
  import { openPrint, pickFiles, toast } from '../lib/ui.svelte';
  import { displayError } from '../lib/zh';
  import Tasks from '../components/Tasks.svelte';
  let { manage }: {manage:boolean} = $props();
  let input = $state<HTMLInputElement>();
  let loading = $state(false);

  async function chooseFile() {
    const [file] = await pickFiles('选择要打印的文件',false);
    if (file && device.initialized) openPrint(file);
  }
  async function upload() {
    if (!input) return;
    const file = input.files?.[0];
    input.value = '';
    if (!file || loading) return;
    loading = true;
    try {
      const f = await prepareFile({name:file.name,blob:file,source:'upload'});
      if (!device.initialized) return;
      try { await saveFile(f); }
      catch { toast('本地文件库不可用，本次仍可打印。'); }
      if (device.initialized) openPrint(f);
    } catch (e) {
      toast(displayError(e,'无法打开文件'),'error');
    } finally { loading = false; }
  }
  let switching = $state(false);
  async function toggleCloud() {
    switching = true;
    try {
      const res = await fetch('/api/cups-match',{method:'POST', headers:{'X-OnePrint-Match':device.cups?.enabled?'off':'on'}});
      if(!res.ok) throw Error();
      toast('已更新匹配设置，正在读取状态');
    } catch { toast('设备忙或连接中断','error'); }
    finally { switching = false; }
  }
</script>
<section class="card card-pad">
  <div class="row wrap">
    <Printer size={23}/>
    <h2 class="grow">{device.model}</h2>
    <a href={manage ? '#/printer' : '#/printers'}>{manage ? '文件打印' : '打印机管理'}</a>
  </div>
  <p class="small muted">{device.online ? device.status : '正在重连'} · A4 黑白单面 · 本次开机已发送 {device.report?.jobs ?? 0} 页</p>
  {#if device.report?.lastJob && manage}
    {@const job = device.report.lastJob}
    <div class="card card-pad actions">
      <h3>上次系统打印 · {job.pages} 页</h3>
      <p>{(job.totalMs/1000).toFixed(2)} 秒 · {job.dual?'双核':'单核'}编码 · {Math.ceil(job.bytes/1024)} KiB</p>
      <p class="small muted">末页输入 {job.lastDpi} dpi · 输出 {job.lastBpp===2?'1200 × 600':'600 × 600'} dpi</p>
      <p class="small muted">等待数据 {device.report.net_ms} ms · 转换 {device.report.convert_ms} ms · USB {device.report.usb_ms} ms（可与转换并行）</p>
    </div>
  {/if}
  {#if device.cups?.generation}
    <div class="card card-pad actions">
      <h3>云端适配与 CUPS 转换</h3>
      <p role="status">{device.cups.message}</p>
      <p class="small muted">默认自动匹配。开启时会向 OnePrint 云端发送设备身份、固件状态及未匹配打印机的型号和指令集。仅在云端匹配到已审核驱动后可转换文档。</p>
      <div class="row wrap actions">
        <a class="btn" href="#/remote">扫码远程打印</a>
        {#if !device.cups.remotePrint}
          <button class="btn" onclick={toggleCloud} disabled={!device.online || switching || device.printing}>{device.cups.enabled?'本次开机暂停匹配':'恢复自动匹配'}</button>
        {/if}
      </div>
    </div>
  {/if}
  {#if !manage}
    <div class="row wrap actions">
      <input hidden type="file" accept="image/*,application/pdf" bind:this={input} onchange={upload}/>
      <button class="btn primary" disabled={loading || device.printing} onclick={()=>input?.click()}><Upload size={17}/>{loading ? '正在读取…' : '选择 PDF 或图片'}</button>
      <button class="btn" disabled={loading || device.printing} onclick={chooseFile}><FolderOpen size={17}/>从本地文件打印</button>
    </div>
    <p class="small muted">文件保存在浏览器内。HP 本地打印不上传文档，云端转换需逐单确认。</p>
  {/if}
</section>
{#if manage}
  <div class="hp" use:mountControls={['summary','runtime','tips']}></div>
  <a href="#/maintenance">查看 USB 诊断与固件版本</a>
{:else}
  {#if device.printing && device.snapshot?.printing}
    <div class="card card-pad row wrap"><span class="grow">正在打印，已提交的页面无法撤回。</span>
      <button class="btn danger" onclick={()=>window.hpBridge.stop()}>停止后续页面</button>
    </div>
  {/if}
  <details hidden={!!device.cups?.generation} class="card card-pad">
    <summary>多张图片、PDF 快印与测试页</summary>
    <div class="hp" use:mountControls={['batchPrint']}></div>
  </details>
  <Tasks compact/>
{/if}
<style>
  section,details,.row.card{margin-bottom:18px}
  summary{cursor:pointer;font-weight:600}
  h2{overflow-wrap:anywhere}
  a{font-size:14px;text-decoration:none}
  p{margin-top:12px}
  .actions{margin-top:22px}
</style>
