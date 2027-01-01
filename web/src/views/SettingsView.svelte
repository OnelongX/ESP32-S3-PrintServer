<script lang="ts">
  import { onMount } from 'svelte';
  import HealthCard from '../components/HealthCard.svelte';
  import DriverPackCard from '../components/DriverPackCard.svelte';
  import Sliders from '@lucide/svelte/icons/sliders-horizontal';
  import Wifi from '@lucide/svelte/icons/wifi';
  import Shield from '@lucide/svelte/icons/shield-check';
  import Cpu from '@lucide/svelte/icons/cpu';
  import Usb from '@lucide/svelte/icons/usb';
  import PrintQuality from '../components/PrintQuality.svelte';
  import StatusLight from '../components/StatusLight.svelte';
  import { requestSettings, SettingsError } from '../lib/settings';
  import DeviceSupport from '../components/DeviceSupport.svelte';
  import MessageSquare from '@lucide/svelte/icons/message-square';
  import RemotePrint from '../components/RemotePrint.svelte';
  import RecoverySettings from '../components/RecoverySettings.svelte';
  import { device } from '../lib/device.svelte';

  let { tab, version, maintenance }: {tab:string; version:string; maintenance:boolean} = $props();
  const tabs = [
    {id:'', label:'打印与灯光', icon:Sliders},
    {id:'network', label:'名称与网络', icon:Wifi},
    {id:'access', label:'账号与访问', icon:Shield},
    {id:'support',label:'扫码与反馈',icon:MessageSquare}
  ];
  const selected = $derived(tabs.find(t=>t.id===tab)?.id ?? '');


  type Network = { setupOnly?: boolean; token: string; mode: 'dhcp' | 'static'; name: string; hostname: string; ip: string; mask: string; gateway: string; dns: string; defaultHostname: string };
  type Hotspot = { token: string; open: boolean; active: boolean };
  type Permissions = { name: string; print: boolean; scan: boolean };
  type Rule = Permissions & { kind: 'ip' | 'mac'; address: string };
  type AccessReply = { token: string; enabled: boolean; setupOnly?: boolean; currentMac?: string; devices: (Permissions & { ip?: string; mac?: string })[] };
  type Access = Omit<AccessReply, 'devices'> & { devices: Rule[] };
  const macPattern = /^[0-9a-f]{2}([:-])(?:[0-9a-f]{2}\1){4}[0-9a-f]{2}$/i;
  const normalizeMac = (value: string) => value.trim().replaceAll('-', ':').toUpperCase();
  const limit = 12;
  const networkUrl = '/api/settings/network';
  const hotspotUrl = '/api/settings/hotspot';
  const accessUrl = '/api/settings/access';
  type Admin = { enabled: boolean; authenticated: boolean; available: boolean; csrf: string };
  let admin = $state<Admin | null>(null);
  const unlocked = $derived(!admin?.enabled || admin.authenticated);
  let adminPassword = $state('');
  let adminConfirm = $state('');
  let adminNote = $state('');
  let adminBusy = $state(false);
  const adminUrl = '/api/settings/admin';
  let network = $state<Network | null>(null);
  let hotspot = $state<Hotspot | null>(null);
  let access = $state<Access | null>(null);
  let accessUnavailable = $state(false);
  let loading = $state(true);
  let savingNetwork = $state(false);
  let savingAccess = $state(false);
  let loadError = $state('');
  let networkNote = $state('');
  let accessNote = $state('');
  let networkError = $state(false);
  let hotspotMode = $state<'open' | 'password'>('open');
  let hotspotPassword = $state('');
  let hotspotConfirm = $state('');
  let hotspotNote = $state('');
  let hotspotError = $state(false);
  let savingHotspot = $state(false);
  let accessError = $state(false);
  let reconnect = $state('');
  let restarting = $state(false);
  const byteSize = (text: string) => new TextEncoder().encode(text).length;

  async function api<T>(url: string, fields?: Record<string, string>): Promise<T> {
    return requestSettings<T>(url, fields ? {
      method: 'POST', headers: { 'Content-Type': 'application/x-espprint-settings' },
      body: new URLSearchParams(fields).toString(),
    } : {});
  }

  let loadingAccess = $state(false);
  let loadingNetwork = $state(false);
  let failedNetwork = $state('');
  let authExpired = $state(false);
  let generation = 0;
  async function loadNetwork(){
    if (loadingNetwork) return;
    const ticket = generation;
    loadingNetwork = true;
    failedNetwork = '';
    authExpired = false;
    try {
      const data = await api<Network>(networkUrl);
      if (generation !== ticket) return;
      if (!data.token || !['dhcp','static'].includes(data.mode)) {
        failedNetwork = '设备返回的网络设置不完整，请重新打开工作台或检查固件版本。';
        return;
      }
      network = data;
      try {
        const hs = await api<Hotspot>(hotspotUrl);
        if (generation !== ticket) return;
        hotspot = hs;
        hotspotMode = hs.open ? 'open' : 'password';
      } catch {
        if (generation === ticket) hotspot = null;
      }
    } catch (err) {
      if (generation !== ticket) return;
      const status = err instanceof SettingsError ? err.status : 0;
      authExpired = status === 401 || status === 403;
      failedNetwork = status === 404 ? '此固件未提供网络设置接口（HTTP 404）。请从设备配网页切换 Wi-Fi。'
        : err instanceof SettingsError ? err.message : '读取网络设置失败，请检查设备连接。';
    } finally {
      if (generation === ticket) loadingNetwork = false;
    }
  }

  $effect(()=>{
    if(loading || loadError || !unlocked) return;
    if ((maintenance || selected === 'network' || selected === 'support') && !network && !loadingNetwork && !failedNetwork) void loadNetwork();
    if (!maintenance && selected === 'access' && !access && !accessUnavailable && !loadingAccess) void loadAccess();
  });

  async function loadAccess() {
    const ticket = generation;
    loadingAccess = true;
    accessUnavailable = false;
    try {
      const acl = await api<AccessReply>(accessUrl);
      if (ticket !== generation) return;
      access = { ...acl, devices: acl.devices.map(({ ip, mac, ...permissions }): Rule => ({
        ...permissions, kind: mac ? 'mac' : 'ip', address: mac ?? ip ?? '',
      })) };
    } catch {
      if(ticket === generation) accessUnavailable = true;
    } finally {
      if(ticket === generation) loadingAccess = false;
    }
  }

  async function load() {
    generation++;
    loadingAccess = loadingNetwork = authExpired = false;
    failedNetwork = '';
    loading = true;
    loadError = '';
    network = null;
    hotspot = null;
    access = null;
    accessUnavailable = false;
    try {
      try {
        admin = await api<Admin>(adminUrl);
      } catch (err) {
        if (!(err instanceof SettingsError && err.status === 404)) throw err;
        admin = null;
      }

    } catch {
      loadError = '无法读取设置。请确认设备在线，并已使用支持工作台设置的固件。';
    } finally {
      loading = false;
    }
  }

  onMount(() => { void load(); });

  async function adminAction(action: 'login' | 'change' | 'logout') {
    if (!admin || adminBusy || savingNetwork || savingAccess || restarting) return;
    adminNote = '';
    if (action === 'change' && (adminPassword !== adminConfirm || !/^[ -~]{16,63}$/.test(adminPassword))) {
      adminNote = '请确认两次密码相同，且使用 16–63 个可打印 ASCII 字符。';
      return;
    }
    adminBusy = true;
    try {
      await api(adminUrl, { token: admin.csrf, action, password: action === 'logout' ? '' : adminPassword });
      adminNote = action === 'change' ? '密码已修改，请使用新密码登录。' : '';
      await load();
    } catch (err) {
      adminNote = err instanceof Error ? err.message : '操作失败，请重试。';
    } finally {
      adminPassword = ''; adminConfirm = ''; adminBusy = false;
    }
  }

  async function saveNetwork(event: SubmitEvent) {
    event.preventDefault();
    if (!network || savingNetwork || savingAccess || restarting) return;
    networkNote = '';
    networkError = false;
    if (byteSize(network.name.trim()) > 63) {
      networkError = true;
      networkNote = '打印机发现名称最多 63 个 UTF-8 字节。';
      return;
    }
    if (!window.confirm('如有变更，保存后设备将重启并短暂断开。确定保存吗？')) return;
    savingNetwork = true;
    const { token, mode, ip, mask, gateway, dns, name, hostname, defaultHostname } = network;
    try {
      const result = await api<{ changed: boolean }>(networkUrl, {
        token, mode, name: name.trim(), hostname: hostname.trim(), ip: mode === 'static' ? ip.trim() : '',
        mask: mode === 'static' ? mask.trim() : '', gateway: mode === 'static' ? gateway.trim() : '',
        dns: mode === 'static' ? dns.trim() : '',
      });
      if (result.changed) {
        const target = mode === 'static' ? ip.trim() : `${hostname.trim() || defaultHostname}.local`;
        reconnect = `http://${target}/#/settings`;
        restarting = true;
        networkNote = '已保存，设备正在重启。请等设备重新上线后打开下面的地址。';
      } else networkNote = '当前设置没有变化，无需重启。';
    } catch (err) {
      networkError = true;
      networkNote = err instanceof Error ? err.message : '保存结果未知，请重新连接后检查。';
    } finally {
      savingNetwork = false;
    }
  }

  async function saveHotspot(event: SubmitEvent) {
    event.preventDefault();
    if (!hotspot || savingHotspot || savingNetwork || savingAccess || restarting) return;
    hotspotNote = '';
    hotspotError = false;
    if (hotspotMode === 'password' && (hotspotPassword !== hotspotConfirm || !/^[ -~]{8,63}$/.test(hotspotPassword))) {
      hotspotError = true;
      hotspotNote = '热点密码需为 8–63 个可打印 ASCII 字符，且两次输入一致。';
      return;
    }
    if (hotspotMode === 'open' && (hotspotPassword || hotspotConfirm)) {
      hotspotError = true;
      hotspotNote = '开放热点不需要填写密码。';
      return;
    }
    savingHotspot = true;
    try {
      const result = await api<Hotspot>(hotspotUrl, {
        token: hotspot.token,
        mode: hotspotMode,
        password: hotspotMode === 'password' ? hotspotPassword : '',
        confirm: hotspotMode === 'password' ? hotspotConfirm : '',
      });
      hotspot = result;
      hotspotPassword = '';
      hotspotConfirm = '';
      hotspotNote = result.active ? '热点设置已保存。当前热点会重新应用安全模式，连接可能短暂中断。' : '热点设置已保存，下次开启 OnePrint 热点时生效。';
    } catch (err) {
      hotspotError = true;
      hotspotNote = err instanceof Error ? err.message : '保存热点设置失败，请重试。';
    } finally {
      savingHotspot = false;
    }
  }

  function addCurrentDevice() {
    if (!access?.currentMac || access.devices.length >= limit) return;
    if (access.devices.some(d => d.kind === 'mac' && normalizeMac(d.address) === access?.currentMac)) {
      accessError = true;
      accessNote = '当前设备的 MAC 已在列表中。';
      return;
    }
    accessError = false;
    accessNote = '';
    access.devices.push({ kind: 'mac', address: access.currentMac, name: '当前设备', print: true, scan: false });
  }

  async function saveAccess(event: SubmitEvent) {
    event.preventDefault();
    if (!access || access.setupOnly || savingAccess || savingNetwork || restarting) return;
    accessNote = '';
    accessError = false;
    if ((access.enabled && !access.devices.length) || access.devices.some(d => !d.address.trim() || !d.name.trim() || byteSize(d.name.trim()) > 47 || (!d.print && !d.scan))) {
      accessNote = '每条规则都要填写 IP 或 MAC 和名称（最多 47 字节），并至少允许打印或扫描中的一项。开启时至少添加一台设备。';
      accessError = true;
      return;
    }
    if (access.devices.some(d => macPattern.test(d.address.trim()) !== (d.kind === 'mac'))) {
      accessError = true;
      accessNote = '请检查地址类型；MAC 示例：02:12:34:56:78:9A。';
      return;
    }
    const fields: Record<string, string> = { token: access.token, enabled: access.enabled ? '1' : '0' };
    for (let i = 0; i < limit; i++) {
      const d = access.devices[i];
      fields[`ip${i}`] = d?.kind === 'mac' ? normalizeMac(d.address) : d?.address.trim() ?? '';
      fields[`name${i}`] = d?.name.trim() ?? '';
      fields[`print${i}`] = d?.print ? '1' : '0';
      fields[`scan${i}`] = d?.scan ? '1' : '0';
    }
    savingAccess = true;
    try {
      await api<{ ok: boolean }>(accessUrl, fields);
      accessNote = '白名单已保存，立即对新请求生效，无需重启。';
    } catch (err) {
      accessError = true;
      accessNote = err instanceof Error ? err.message : '保存失败，请重试。';
    } finally {
      savingAccess = false;
    }
  }
  let rebootBusy = $state(false);
  let rebootNote = $state('');
  async function rebootDevice() {
    if (rebootBusy) return;
    if (!confirm('确定重启设备？重启期间打印和扫描会短暂中断。')) return;
    rebootBusy = true;
    rebootNote = '';
    try {
      const reply = await fetch('/api/reboot', {
        method: 'POST',
        headers: { 'Content-Type': 'application/x-espprint-settings' },
      });
      if (reply.status === 401) throw new Error('请先输入设备管理密码。');
      if (reply.status === 409) throw new Error('设备正在处理任务，请在空闲后重试。');
      if (reply.status === 503) throw new Error('设备无法启动重启任务，请稍后重试。');
      if (!reply.ok) throw new Error('重启请求失败，请检查设备连接。');
      rebootNote = '设备正在重启，约 10 秒后恢复。';
    } catch (err) {
      rebootNote = err instanceof Error ? err.message : '重启失败，请重试。';
    } finally {
      rebootBusy = false;
    }
  }
</script>

<div class="settings">
  {#if maintenance}
    <section class="card card-pad">
      <h2>OnePrint 固件</h2>
      <div class="fw row wrap">
        <Cpu size={32}/>
        <strong class="grow">OnePrint {version}</strong>
        {#if version}<a class="btn primary" href="/update">固件更新</a>{:else}<small>暂未获取固件版本</small>{/if}
      </div>
      <a class="row" href="/usb-diagnostics.html" target="_blank" rel="noopener noreferrer"><Usb size={19}/> USB 诊断</a>
    </section>
  {:else}
    <nav aria-label="设置分类">
      {#each tabs as item}
        <a href={'#/settings'+(item.id ? '/'+item.id : '')} aria-current={selected===item.id ? 'page' : undefined}>
          <item.icon size={17}/>{item.label}
        </a>
      {/each}
    </nav>
  {/if}
  {#if !maintenance && selected==='network' && (!network || failedNetwork) && unlocked && !authExpired}
    <section class="card card-pad" aria-label="设备配网">
      <div class="row wrap"><h2 class="grow">无线网络</h2>
        <a class="btn" href="/setup"><Wifi size={16}/>切换 Wi-Fi</a>
      </div>
      <p class="muted small">当前地址：{device.network?.ipv4 || '—'} · 配网页可独立打开。</p>
    </section>
  {/if}
  {#if loading}
    <p role="status">正在读取设置…</p>
  {:else if loadError}
    <div class="card card-pad"><p role="alert">{loadError}</p><button class="btn" onclick={load}>重试</button></div>
  {:else}
    {#if unlocked && !maintenance && !selected}
      <PrintQuality />
      <section class="card card-pad" aria-label="灯光设置">
        <StatusLight detail />
      </section>
    {/if}
    {#if admin && (!unlocked || (!maintenance && selected==='access'))}
      <section class="card card-pad" aria-labelledby="admin-heading">
        <h2 id="admin-heading">管理员保护</h2>
        {#if !admin.available}
          <p role="alert">管理员凭据暂不可用。管理操作已锁定，请现场恢复；打印扫描不受影响。</p>
        {:else if !admin.enabled}
          <p>尚未启用 · 仅适合可信局域网。</p>
          <p class="muted small">首次启用或忘记密码：现场进入配网模式，修改默认热点密码，重新进入私有热点后打开「工作台管理员设置」。启用后日常管理无需按键。</p>
        {:else if !admin.authenticated}
          <form onsubmit={(event) => { event.preventDefault(); void adminAction('login'); }}>
            <fieldset disabled={adminBusy}>
              <label class="field">管理员密码<input class="input" type="password" required maxlength="63" autocomplete="current-password" bind:value={adminPassword} /></label>
              <button class="btn primary">{adminBusy ? '正在登录…' : '登录管理员'}</button>
            </fieldset>
          </form>
        {:else}
          <p>已登录 · 会话最长 8 小时，重启后需重新登录。</p>
          <form onsubmit={(event) => { event.preventDefault(); void adminAction('change'); }}>
            <fieldset disabled={adminBusy || savingNetwork || savingAccess || restarting}>
              <label class="field">新管理员密码<input class="input" type="password" minlength="16" maxlength="63" required autocomplete="new-password" bind:value={adminPassword} /></label>
              <label class="field">确认管理员密码<input class="input" type="password" minlength="16" maxlength="63" required autocomplete="new-password" bind:value={adminConfirm} /></label>
              <div class="row wrap"><button class="btn primary">修改密码</button><button class="btn" type="button" onclick={() => void adminAction('logout')}>退出登录</button></div>
            </fieldset>
          </form>
        {/if}
        {#if adminNote}<p role="status">{adminNote}</p>{/if}
        <small class="muted">局域网网页仍使用 HTTP，请勿在公共网络输入密码。签名固件升级和现场恢复保留独立授权。</small>
      </section>
    {/if}
    {#if maintenance && unlocked}
    <HealthCard />
    <DriverPackCard />
    <section class="card card-pad" aria-labelledby="reboot-heading">
      <h2 id="reboot-heading">重启设备</h2>
      <p class="muted small">设置保存后若未自动生效，可在此重启。重启期间打印、扫描和网页会短暂中断。</p>
      {#if rebootNote}<p role="status">{rebootNote}</p>{/if}
      <button class="btn" type="button" disabled={rebootBusy} onclick={() => void rebootDevice()}>{rebootBusy ? '正在重启…' : '重启设备'}</button>
    </section>
    {/if}
    {#if unlocked && (maintenance || selected==='network' || selected==='support')}
    {#if failedNetwork}
      <div class="card card-pad">
        <p role="alert">{failedNetwork}</p>
        <div class="row wrap">
          <button class="btn" onclick={() => authExpired ? load() : loadNetwork()}>{authExpired ? '重新检查登录状态' : '重试读取网络设置'}</button>
          {#if (maintenance || selected==='support') && !authExpired}
            <a class="btn" href="/setup"><Wifi size={16}/>打开配网页</a>
          {/if}
        </div>
      </div>
    {:else if !network}
      <p role="status">正在读取设置…</p>
    {:else if selected==='support' && !maintenance}
      <div class="support-panels">
        <div><RemotePrint csrf={network.token} /></div>
        <DeviceSupport csrf={network.token} />
      </div>
    {:else if maintenance}
      <RemotePrint csrf={network.token} />
      <RecoverySettings csrf={network.token} />
    {:else if network.setupOnly}
      <section class="card card-pad" aria-label="首次配网">
        <h2>连接 Wi-Fi</h2>
        <p>设备正在配网模式。连接 2.4 GHz Wi-Fi 后，即可设置打印机名称和静态 IP。</p>
        <div class="row wrap">
          <a class="btn primary" href="/setup"><Wifi size={16}/>立即配网</a>
          <button class="btn" disabled={loadingNetwork} onclick={loadNetwork}>{loadingNetwork ? '正在刷新…' : '刷新连接状态'}</button>
        </div>
      </section>
    {:else}
    <section class="card card-pad" aria-labelledby="network-heading">
      <div class="row wrap"><h2 class="grow" id="network-heading">名称与网络</h2>
        <a class="btn" href="/setup"><Wifi size={16}/>切换 Wi-Fi</a>
      </div>
      <p class="muted small">当前地址：{device.network?.ipv4 || '—'}　·　名称或网络改动需重启设备，不会更改 Wi-Fi 密码。</p>
      <form onsubmit={saveNetwork}>
        <fieldset disabled={savingNetwork || savingAccess || restarting}>
          <div class="fields">
            <label class="field">打印机发现名称<input class="input" maxlength="63" bind:value={network.name} placeholder={device.printer?.name ?? '留空使用默认名称'} /><small class="muted">AirPrint 中显示的名称，支持中文。留空恢复默认。</small></label>
            <label class="field">局域网主机名<input class="input" maxlength="32" pattern={'[A-Za-z0-9](?:[A-Za-z0-9\\-]{0,30}[A-Za-z0-9])?'} autocapitalize="none" spellcheck="false" bind:value={network.hostname} placeholder={network.defaultHostname} /><small class="muted">用于 .local 网页地址；不填写 .local 后缀。</small></label>
            <label class="field">IPv4 地址模式<select class="input" bind:value={network.mode}><option value="dhcp">自动获取（DHCP）</option><option value="static">静态 IPv4</option></select></label>
          </div>
          {#if network.mode === 'static'}
            <p class="muted small">请使用未占用的同网段地址，建议先在路由器中预留。</p>
            <div class="fields">
              <label class="field">IPv4 地址<input class="input" maxlength="15" inputmode="decimal" required bind:value={network.ip} placeholder="192.168.1.50" /></label>
              <label class="field">子网掩码<input class="input" maxlength="15" inputmode="decimal" required bind:value={network.mask} placeholder="255.255.255.0" /></label>
              <label class="field">默认网关<input class="input" maxlength="15" inputmode="decimal" required bind:value={network.gateway} placeholder="192.168.1.1" /></label>
              <label class="field">DNS（可选）<input class="input" maxlength="15" inputmode="decimal" bind:value={network.dns} placeholder="留空使用默认网关" /></label>
            </div>
          {/if}
          <button class="btn primary">{savingNetwork ? '正在保存…' : '保存名称与网络'}</button>
        </fieldset>
      </form>
      {#if networkNote}<p role={networkError ? 'alert' : 'status'}>{networkNote}</p>{/if}
      {#if reconnect}
        <p><a href={reconnect} onclick={(event) => {
          if (reconnect === location.href) { event.preventDefault(); location.reload(); }
        }}>重新打开工作台：{reconnect}</a></p>
      {/if}
      <small class="muted">如果新地址无法访问，可长按 BOOT 约 6 秒进入配网热点恢复 DHCP。</small>
    </section>

    {#if hotspot}
      <section class="card card-pad" aria-labelledby="hotspot-heading">
        <h2 id="hotspot-heading">设备热点</h2>
        <p class="muted small">OnePrint 热点用于手机配网和设备维护，不影响家里的 Wi-Fi。默认开放，按需切换为 WPA2 密码热点。密码只保存在设备中，不会上传云端。</p>
        <form onsubmit={saveHotspot}>
          <fieldset disabled={savingHotspot || savingNetwork || savingAccess || restarting}>
            <label class="field">安全方式
              <select class="input" bind:value={hotspotMode} onchange={() => { hotspotPassword = ''; hotspotConfirm = ''; }}>
                <option value="open">开放热点（无需密码）</option>
                <option value="password">WPA2 密码热点</option>
              </select>
            </label>
            {#if hotspotMode === 'password'}
              <div class="fields">
                <label class="field">热点密码<input class="input" type="password" minlength="8" maxlength="63" autocomplete="new-password" bind:value={hotspotPassword} placeholder="8–63 个字符" /></label>
                <label class="field">确认热点密码<input class="input" type="password" minlength="8" maxlength="63" autocomplete="new-password" bind:value={hotspotConfirm} placeholder="再次输入热点密码" /></label>
              </div>
            {/if}
            <button class="btn primary">{savingHotspot ? '正在保存…' : '保存热点设置'}</button>
          </fieldset>
        </form>
        {#if hotspotNote}<p role={hotspotError ? 'alert' : 'status'}>{hotspotNote}</p>{/if}
        <small class="muted">修改当前热点时，已连接热点的手机可能会断开。重新连接后打开 192.168.4.1。</small>
      </section>
    {/if}

    {/if}
    {/if}
    {#if unlocked && !maintenance && selected==='access'}
    {#if accessUnavailable}
      <section class="card card-pad">
        <p role="alert">无法读取打印／扫描白名单。</p>
        <button class="btn" type="button" onclick={loadAccess}>重试读取白名单</button>
      </section>
    {:else if access}
    <section class="card card-pad" aria-labelledby="access-heading">
      <h2 id="access-heading">打印／扫描白名单</h2>
      <p class="muted small">默认关闭；开启后按客户端的 IP 或 MAC 放行，每条规则可分别授权打印和扫描。MAC 适合 DHCP 客户端，仅限同一二层网络；iPhone 请使用当前 Wi‑Fi 的固定私有地址。</p>
      {#if access.setupOnly}
        <p role="status">白名单当前只读。请连接设备配网热点后修改。</p>
      {/if}
      <form onsubmit={saveAccess}>
        <fieldset disabled={access.setupOnly || savingAccess || savingNetwork || restarting}>
          <label class="check"><input type="checkbox" bind:checked={access.enabled} /> 启用白名单</label>
          {#each access.devices as rule, i}
            <fieldset class="rule">
              <legend>设备 {i + 1}</legend>
              <div class="fields">
                <label class="field">设备名称<input class="input" required maxlength="47" bind:value={rule.name} placeholder="我的 iPhone" /></label>
                <label class="field">地址类型<select class="input" bind:value={rule.kind} onchange={() => rule.address = ''}>
                  <option value="ip">IP 地址</option><option value="mac">MAC 地址</option>
                </select></label>
                <label class="field">{rule.kind === 'mac' ? 'MAC 地址' : 'IPv4 或 IPv6 地址'}<input class="input" required maxlength={rule.kind === 'mac' ? 17 : 45} spellcheck="false" autocapitalize="none" bind:value={rule.address} placeholder={rule.kind === 'mac' ? '02:12:34:56:78:9A' : '192.168.1.25'} /></label>
              </div>
              <div class="row wrap">
                <label class="check"><input type="checkbox" bind:checked={rule.print} /> 允许打印</label>
                <label class="check"><input type="checkbox" bind:checked={rule.scan} /> 允许扫描</label>
                <button type="button" class="btn ghost" aria-label={`移除设备 ${i + 1}`} onclick={() => access?.devices.splice(i, 1)}>移除</button>
              </div>
            </fieldset>
          {/each}
          <div class="row wrap">
            <button type="button" class="btn" disabled={access.devices.length >= limit} onclick={() => access?.devices.push({ kind: 'ip', address: '', name: '', print: true, scan: false })}>添加设备</button>
            <button type="button" class="btn" disabled={!access.currentMac || access.devices.length >= limit} onclick={addCurrentDevice}>添加当前设备</button>
            <button class="btn primary">{savingAccess ? '正在保存…' : '保存白名单'}</button>
            <small class="muted">{access.devices.length} / {limit} 台</small>
          </div>
        </fieldset>
      </form>
      {#if !access.currentMac}<small class="muted">未识别到当前设备的 MAC。可手动填入；如果设备无法识别该设备，请改用 IP 规则。</small>{/if}
      {#if accessNote}<p role={accessError ? 'alert' : 'status'}>{accessNote}</p>{/if}
      <small class="muted">白名单只限制打印和扫描。MAC 可被冒用，不是管理鉴权。{admin?.enabled ? '管理操作需管理员登录。' : '当前未启用管理员保护，仅限可信网络使用。'}</small>
    </section>
    {:else}
      <p role="status">正在读取白名单…</p>
    {/if}
    {/if}
  {/if}
</div>

<style>
  .support-panels{display:grid;gap:18px;grid-template-columns:repeat(auto-fit,minmax(min(100%,350px),1fr));align-items:start}
  .support-panels>div{display:grid;gap:18px;min-width:0}
  .support-panels :global(.card){min-width:0}
  nav{display:flex;gap:32px;border-bottom:1px solid var(--border)}
  nav a{display:flex;align-items:center;gap:8px;color:var(--muted);padding:0 4px 15px;min-height:44px;text-decoration:none}
  nav a[aria-current]{color:var(--accent);font-weight:650;box-shadow:0 3px var(--accent)}
  .fw{background:var(--accent-soft);border-radius:14px;padding:18px;overflow-wrap:anywhere}
  a.btn{text-decoration:none}
  @media(max-width:760px){
    nav{gap:4px;justify-content:space-between;flex-wrap:wrap}
    nav a :global(svg){display:none}
    nav a{font-size:clamp(11px,3.3vw,14px);padding:0 1px 9px;gap:5px}
  }
  .settings { margin: auto; display: grid; gap: 18px; }

  section { display: grid; gap: 12px; min-width: 0; }
  fieldset { min-width: 0; border: 0; padding: 0; margin: 0; display: grid; gap: 14px; justify-items: start; }
  .fields { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 10px 14px; width: 100%; }
  .field { display: grid; gap: 4px; align-content: start; min-width: 0; }
  .input { width: 100%; }
  .check { display: inline-flex; gap: 6px; align-items: center; min-height: 36px; }
  .rule { width: 100%; border: 1px solid var(--border); border-radius: 10px; padding: 10px 12px; }
  legend { padding: 0 5px; font-weight: 600; }
  a { overflow-wrap: anywhere; }
  @media(max-width: 620px) { .fields { grid-template-columns: 1fr; } }
</style>
