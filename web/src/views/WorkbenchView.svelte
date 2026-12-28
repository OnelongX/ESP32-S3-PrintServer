<script lang="ts">
  import ArrowUpRight from '@lucide/svelte/icons/arrow-up-right';
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import Usb from '@lucide/svelte/icons/usb';
  import QrCode from '@lucide/svelte/icons/qr-code';
  import Wifi from '@lucide/svelte/icons/wifi';
  import Printer from '@lucide/svelte/icons/printer';
  import MonitorCog from '@lucide/svelte/icons/monitor-cog';
  import Folder from '@lucide/svelte/icons/folder-open';
  import Crop from '@lucide/svelte/icons/crop';
  import Contact from '@lucide/svelte/icons/contact';
  import Files from '@lucide/svelte/icons/files';
  import Download from '@lucide/svelte/icons/download';
  import Tasks from '../components/Tasks.svelte';
  import machine from '../printer.svg?inline';
  import { device } from '../lib/device.svelte';
  const tools = [
    {label:'本地文件',icon:Folder,path:'files'},
    {label:'裁剪旋转',icon:Crop,path:'process/crop'},
    {label:'证件拼版',icon:Contact,path:'process/card'},
    {label:'合并 PDF',icon:Files,path:'process/merge'}
  ];
  const ip = $derived(device.online && device.network?.ipv4 && device.network.ipv4 !== '0.0.0.0'
    && /^\d{1,3}(\.\d{1,3}){3}$/.test(device.network.ipv4) ? device.network.ipv4 : '');
  const problem = $derived(!device.online || (!device.ready && !device.printing));
  const label = $derived(!device.online ? '正在重连' : device.printing ? '正在打印' :
    device.ready ? '打印机就绪' : device.cups?.remoteOnline ? '远程打印已联网' : device.status);
</script>
<div class="desk">
  <section class="device" aria-label="设备状态">
    <svg class="waves" viewBox="0 0 1000 280" preserveAspectRatio="none" aria-hidden="true">
      {#each Array(46) as _, i}
        <path d={`M${210+i*2} 304 C${490+i*1.6} ${305-i*3.1} ${504+i*2.1} ${42+i*4.4} 798 ${88+i*.9} S1000 ${30+i*5.1} 1120 ${-93+i*2.5}`} stroke="#a8fbe6" opacity={.10+Math.abs(i-35)/150} fill="none"/>
      {/each}
    </svg>
    <img src={machine} alt=""/>
    <div class="summary">
      <div class="state" title={device.status}><span class:problem={problem && !device.cups?.remoteOnline}><i></i>{label}</span>
        {#if device.online && device.usb}
          <Usb size={15}/>USB 连接
        {/if}
      </div>
      <h2>{device.online ? device.model : 'OnePrintHP'}</h2>
      <div class="lan">
        <Wifi size={16}/>内网 IP
        {#if ip}<a href={'http://' + ip + '/'}>{ip}<ArrowUpRight size={15} aria-hidden="true" /></a>
        {:else}<span>{device.online ? '暂未连接' : '等待读取'}</span>{/if}
      </div>
    </div>
    <div class="actions">
      <a href="#/printer"><Printer size={20}/>文件打印</a>
      <a href="#/printers"><MonitorCog size={20}/>打印机管理</a>
    </div>
  </section>
  {#if device.online && !ip}
    <div class="notice">连接家庭 Wi-Fi 后，手机和电脑可在局域网内打印。<a href="/setup">连接 Wi-Fi</a></div>
  {/if}
  {#if problem}
    <div class="notice" role="status">{device.activity}
      {#if device.online}<a href="#/printers">打印机管理</a>{/if}
    </div>
  {/if}
  <div class="columns">
    <Tasks compact />
    <section class="quick card card-pad">
      <div class="row"><h2 class="grow">快捷设置</h2><a href="#/settings">全部设置 <ChevronRight size={16}/></a></div>
      <a class="quickline" href="/setup"><Wifi size={17}/>Wi-Fi 配网 <span>{device.ssid || '设置 Wi-Fi'}</span><ChevronRight size={16}/></a>
      <a class="quickline" href="#/remote"><QrCode size={17}/>扫码远程打印 <span>{device.cups?.remotePrint?'查看二维码':'设置'}</span><ChevronRight size={16}/></a>
      <a class="quickline" href="#/printers"><Usb size={17}/>HP 驱动 <span>{device.driver}</span><ChevronRight size={16}/></a>
      <a class="quickline" href="#/maintenance"><Download size={17}/>固件更新 <span>V{device.version}</span><ChevronRight size={16}/></a>
    </section>
    <section class="tools card card-pad">
      <h2>文件与工具</h2>
      <div>
        {#each tools as tool}
          <a href={'#/'+tool.path}><i><tool.icon size={22}/></i>{tool.label}</a>
        {/each}
      </div>
    </section>
  </div>
</div>
<style>
  a{display:inline-flex;align-items:center;gap:6px;text-decoration:none}
  .device{position:relative;isolation:isolate;overflow:hidden;padding:32px 39px;color:white;border-radius:22px;
    background:radial-gradient(ellipse 38% 110% at 78% 86%,#60b7a1aa,transparent 73%),radial-gradient(ellipse 40% 115% at 103% -10%,#41bea488,transparent 85%),linear-gradient(115deg,#073c38,#07554b 48%,#157366 92%);
    box-shadow:0 7px 14px #0659450a}
  .waves,.device:before{position:absolute;inset:0;width:100%;height:100%;z-index:-2}
  .device:before{content:'';background:radial-gradient(#e3fff6 1px,transparent 1.2px) 0 0/16px 16px;mask-image:linear-gradient(104deg,transparent 44%,black 60%,transparent 79%);opacity:.12}
  img{width:min(39%,363px);position:absolute;right:6.5%;top:50%;transform:translateY(-48%);filter:drop-shadow(0 10px 8px #00252144);z-index:-1}
  .summary{width:57%}
  .state,.state span,.lan,.actions{display:flex;align-items:center;gap:7px;flex-wrap:wrap}
  .state{font-size:13px;color:#d0eee6}
  .state span{font-weight:550;color:#b4ffdd;background:#62f2c219;border:1px solid #94ebcf30;border-radius:30px;padding:4px 11px;margin-right:7px}
  .state .problem{color:#ffdfa1}
  .state i{height:7px;width:7px;border-radius:50%;background:currentColor}
  .device h2{font-size:clamp(26px,2.8vw,37px);letter-spacing:-.75px;overflow-wrap:anywhere;margin:11px 0 6px;line-height:1.3}
  .lan{color:#c0e3dd;font-size:14px;min-height:30px}
  .lan a{color:white;font-weight:600;font-size:17px;letter-spacing:.35px}
  .actions{margin-top:26px;gap:14px}
  .actions a{height:46px;min-width:142px;justify-content:center;border:1px solid #d8fff64d;border-radius:12px;color:white;background:#ffffff11;font-weight:600;gap:10px}
  .actions a:first-child{background:#fbfffd;color:#07594b}
  .actions a:hover{background:#b0f7e1;color:#083d33}
  .notice{font-size:14px;background:var(--warn-soft);color:var(--warn);border-radius:12px;margin-top:14px;padding:12px 16px;overflow-wrap:anywhere}
  .notice a{margin-left:10px}
  .columns{display:grid;margin-top:20px;gap:20px;grid-template-columns:minmax(0,1.48fr) minmax(325px,1fr)}
  .columns :global(.tasks){grid-row:span 2}
  .quick a{font-size:13px;gap:3px}
  .quick .quickline{display:flex;gap:9px;color:var(--text);padding:14px 0;border-top:1px solid var(--border)}
  .quickline span{margin-left:auto;color:var(--muted);overflow:hidden;white-space:nowrap;text-overflow:ellipsis;max-width:56%}
  .quick .row{margin-bottom:10px}
  .tools>div{display:flex;justify-content:space-between;gap:4px;margin-top:22px}
  .tools a{color:var(--text);font-size:13px;flex-direction:column;gap:10px}
  .tools i{width:45px;height:45px;display:grid;place-items:center;border-radius:14px;background:#e8f3ff;color:#3481d9}
  .tools a:nth-child(2) i{background:#def7ec;color:#099573}
  .tools a:nth-child(3) i{background:#f0ecff;color:#8262cc}
  .tools a:nth-child(4) i{background:#ffeedf;color:#dc7134}
  @media(max-width:1060px){.columns{grid-template-columns:minmax(0,1fr) 305px}.device{padding:28px}.tools a{font-size:12px}}
  @media(max-width:760px){
    .device{padding:18px 18px 17px;border-radius:18px}
    .summary{width:65%}
    .state{font-size:11px;gap:4px}
    .state span{padding:3px 7px;gap:5px;margin-right:3px}
    .waves{width:100%;top:-16%;opacity:.55;mask-image:linear-gradient(0deg,transparent,black 35%)}
    img{width:38%;max-width:185px;top:37%;right:.7%}
    .device h2{font-size:clamp(17px,5vw,28px);letter-spacing:-.4px;margin:10px 0 4px}
    .lan{font-size:12px;gap:4px;min-height:24px}
    .lan a{font-size:14px;letter-spacing:0;gap:3px}
    .actions{gap:10px;margin-top:19px}
    .actions a{min-width:0;flex:1;font-size:14px;height:43px;gap:7px}
    .columns{grid-template-columns:100%;margin-top:14px;gap:14px}
    .quick{grid-row:1;padding-block:16px 6px}
    .quick .row{margin-bottom:4px}

    .tools{padding-block:13px}
    .tools>div{margin-top:10px}
    .tools i{width:38px;height:38px;border-radius:12px}
    .tools a{gap:6px}
  }
  @media(max-width:370px){.device{padding-inline:12px}.summary{width:68%}img{width:33%}}
</style>
