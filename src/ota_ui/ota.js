/* Online OTA helpers */
const official='https://oneprint.cloud', target='esp32s3-n16r8';
function numbers(v){const m=typeof v==='string'&&v.length<32&&/^(\d+)\.(\d+)\.(\d+)(?:-[A-Za-z0-9.-]+)?$/.exec(v);if(!m||m.slice(1).some(n=>+n>65535))throw Error();return m.slice(1).map(Number)}
async function onlineBytes(url,max,exact,ms){const r=await fetch(url,{credentials:'omit',redirect:'error',referrerPolicy:'no-referrer',signal:AbortSignal.timeout(ms)});const n=Number(r.headers.get('content-length'));if(!r.ok||!Number.isInteger(n)||n<1||n>max||exact&&n!==exact||!r.body)throw Error();const out=new Uint8Array(n), reader=r.body.getReader();let at=0,ok=false;try{for(;;){const {done,value}=await reader.read();if(done)break;if(value.length>n-at)throw Error();out.set(value,at);at+=value.length}if(at!==n)throw Error();ok=true;return out}finally{if(!ok)await reader.cancel().catch(()=>{});reader.releaseLock()}}
async function onlineCheck(current){const meta=JSON.parse(new TextDecoder().decode(await onlineBytes(official+'/api/v1/ota/'+target+'/stable.json',1024,0,8000)));if(meta.schema!==1||meta.target!==target||meta.channel!=='stable')throw Error();const r=meta.release;if(r===null)return null;if(!r||!Number.isInteger(r.size)||r.size<4236||r.size>4194444||typeof r.sha256!=='string'||!/^[a-f0-9]{64}$/.test(r.sha256)||r.url!==official+'/ota/v1/'+target+'/'+r.sha256+'.espota')throw Error();const a=numbers(r.version),b=numbers(current), i=a.findIndex((n,j)=>n!==b[j]);return i>=0&&a[i]>b[i]?r:null}
async function onlinePackage(r){const data=await onlineBytes(r.url,4194444,r.size,300000),dec=new TextDecoder();if(dec.decode(data.subarray(0,8))!=='ESPSIGN1'||dec.decode(data.subarray(8,40)).split('\0')[0]!==r.version)throw Error();return data}
/* End online OTA helpers */

const $ = id => document.getElementById(id);
const image = $('image'), code = $('code');
const wait = ms => new Promise(resolve => setTimeout(resolve, ms));
let status = null, offer = null, busy = false, interacted = false, epoch = 0;
let fileVersion = '', fileVersionError = '', fileReadEpoch = 0;

// The device rejects a signed package that is not strictly newer. Checking the
// version here avoids uploading a full 2 MB body only to lose the connection
// when the device answers before consuming it.
function versionNumbers(v) {
  const m = typeof v === 'string' && v.length < 32 &&
    /^(\d+)\.(\d+)\.(\d+)(?:-[A-Za-z0-9.-]+)?$/.exec(v);
  if (!m || m.slice(1).some(n => +n > 65535)) return null;
  return m.slice(1).map(Number);
}

function newerVersion(candidate, current) {
  const a = versionNumbers(candidate), b = versionNumbers(current);
  if (!a || !b) return false;
  for (let i = 0; i < 3; i++) if (a[i] !== b[i]) return a[i] > b[i];
  return false;
}

function signedIssue() {
  if (fileKind(image.files[0]) !== 'signed') return '';
  if (fileVersionError) return fileVersionError;
  if (!fileVersion) return '无法读取签名包版本，请重新选择文件。';
  if (status && !newerVersion(fileVersion, status.version))
    return `目标版本 ${fileVersion} 不高于当前 ${status.version}，不能上传。请选择更高版本。`;
  return '';
}

async function readState() {
  const timer = new AbortController();
  const timeout = setTimeout(() => timer.abort(), 4500);
  try {
    const r = await fetch('/update/status', {cache: 'no-store', signal: timer.signal});
    if (!r.ok || !r.headers.get('content-type')?.startsWith('text/plain')) throw Error();
    const [version, slot, verify, guard, ...extra] = (await r.text()).trim().split(/\r?\n/);
    if (!version || !slot || !['valid', 'pending', 'unknown'].includes(verify) ||
        !['locked', 'armed', 'uploading'].includes(guard) || extra.length) throw Error();
    return {version, slot, verify, guard};
  } finally { clearTimeout(timeout); }
}

function fileKind(file) {
  if (/\.espota$/i.test(file?.name)) return 'signed';
  if (/\.bin$/i.test(file?.name)) return 'raw';
  return '';
}

function canInstall(s, kind, pin) {
  if (!s || s.guard === 'uploading') return false;
  if (kind === 'signed') return s.verify === 'valid';
  return kind === 'raw' && s.verify !== 'pending' && s.guard === 'armed' && /^\d{8}$/.test(pin);
}

function render() {
  const kind = fileKind(image.files[0]);
  const issue = signedIssue();
  const connection = $('connection');
  connection.classList.toggle('offline', !status);
  connection.lastChild.textContent = status ? ' 设备在线' : busy ? ' 等待设备' : ' 暂未连接';
  $('version').textContent = status?.version ?? '—';
  $('partition').textContent = status?.slot ?? '—';
  $('verified').textContent = status ? {valid: '已确认', pending: '等待确认', unknown: '未确认'}[status.verify] : '—';
  $('guard').textContent = status ? {armed: '已解锁', uploading: '更新中', locked: '未解锁'}[status.guard] : '—';
  $('check').disabled = busy || !status || status.guard === 'uploading';
  $('install').hidden = $('offer').hidden = !offer;
  $('offered-version').textContent = offer?.version ?? '';
  $('install').disabled = busy || !offer || !canInstall(status, 'signed');
  $('check').classList.toggle('primary', !offer);
  image.disabled = busy;
  image.closest('.file-row').classList.toggle('inactive', busy);
  code.disabled = busy;
  $('go').disabled = busy || !canInstall(status, kind, code.value) ||
                    (kind === 'signed' && !!issue);
  $('code-field').hidden = kind !== 'raw';
  const file = image.files[0];
  $('file-name').textContent = file
    ? `${file.name}${fileVersion ? ` · ${fileVersion}` : ''}${issue ? '（不可上传）' : ''}`
    : '尚未选择文件';
  if (!busy && kind === 'signed' && issue) message(issue, 'error');
}

function message(text, tone = '') {
  $('result').textContent = text;
  $('result').dataset.tone = tone;
}

function progress(value) {
  $('bar').hidden = $('percent').hidden = value == null;
  if (value == null) return;
  $('bar').value = value;
  $('percent').textContent = `${value}%`;
}

async function poll() {
  if (!busy) {
    const id = epoch;
    let current;
    try { current = await readState(); } catch { current = null; }
    if (id === epoch) {
      status = current;
      render();
      if (!interacted) message(status ? '尚未开始更新。' : '无法读取设备状态，正在重试…', status ? '' : 'error');
    }
  }
  setTimeout(poll, 1800);
}

function start() {
  if (busy) return false;
  ++epoch;
  busy = interacted = true;
  progress(null);
  render();
  return true;
}

function finish() {
  busy = false;
  render();
}

$('check').addEventListener('click', async () => {
  if (!start()) return;
  offer = null;
  render();
  message('正在检查官方稳定版…');
  try {
    status = await readState();
    offer = await onlineCheck(status.version);
    message(offer ? `发现新版本 ${offer.version}，可下载并安装。` : '当前没有可用的稳定版更新。');
  } catch { message('检查失败，请确认打印桥在线，且浏览器可访问 oneprint.cloud。', 'error'); }
  finally { finish(); }
});

image.addEventListener('change', async () => {
  const seq = ++fileReadEpoch;
  const file = image.files[0], kind = fileKind(file);
  fileVersion = '';
  fileVersionError = '';
  code.value = '';
  if (kind === 'raw') $('bin-help').open = true;
  interacted = true;
  progress(null);
  if (!file) {
    message('尚未开始更新。');
  } else if (!kind) {
    message('请选择 .espota 签名包或 .bin 应用镜像。', 'error');
  } else if (kind === 'raw') {
    message('请在设备上解锁手动更新，并输入串口显示的 8 位验证码。');
  } else {
    try {
      const header = new TextDecoder().decode(await file.slice(0, 40).arrayBuffer());
      if (seq !== fileReadEpoch) return;
      if (!header.startsWith('ESPSIGN1')) {
        fileVersionError = '不是有效的 .espota 签名包，请重新选择。';
      } else {
        fileVersion = header.slice(8).split('\0')[0];
        if (!versionNumbers(fileVersion)) fileVersionError = '签名包版本无法识别，请重新选择。';
        else if (status && !newerVersion(fileVersion, status.version))
          fileVersionError = `目标版本 ${fileVersion} 不高于当前 ${status.version}，不能上传。请选择更高版本。`;
      }
    } catch {
      if (seq === fileReadEpoch) fileVersionError = '无法读取签名包头部，请重新选择。';
    }
    if (seq !== fileReadEpoch) return;
    message(fileVersionError || '已选择签名包，可以上传到设备校验。', fileVersionError ? 'error' : '');
  }
  render();
});
code.addEventListener('input', render);

function send(body, signed, token) {
  return new Promise((resolve, reject) => {
    const x = new XMLHttpRequest();
    x.open('POST', signed ? '/update/signed' : '/update');
    x.timeout = 115000;
    x.setRequestHeader('Content-Type', 'application/octet-stream');
    if (token) x.setRequestHeader('X-Print-Token', token);
    progress(0);
    x.upload.onprogress = e => {
      if (!e.lengthComputable) return;
      const percent = Math.round(e.loaded * 100 / e.total);
      progress(percent);
      if (percent === 100) message('上传完成，等待设备校验固件…');
    };
    x.onload = () => resolve(x);
    x.onerror = x.ontimeout = x.onabort = () => reject(Error('连接中断。请查看当前版本和设备状态后再试。'));
    x.send(body);
  });
}

async function confirmBoot(before, expected) {
  let sawNewSlot = false;
  for (let i = 0; i < 70; i++) {
    await wait(3000);
    try { status = await readState(); }
    catch { status = null; render(); continue; }
    render();
    const changed = status.slot !== before.slot;
    if (changed && status.verify === 'valid' && (!expected || expected === status.version)) {
      offer = null;
      image.value = '';
      $('file-name').textContent = '尚未选择文件';
      message(`更新完成：${status.version}，设备已确认新固件。`, 'success');
      return;
    }
    if (!changed && sawNewSlot && status.verify === 'valid') break;
    sawNewSlot ||= changed;
    if (changed) message('新版已启动，等待设备确认…');
  }
  throw Error('未确认更新成功。设备可能已回滚，请核对当前版本。');
}

async function upload(body, signed, before, expected) {
  message('正在上传固件，请保持设备供电…');
  let token = '';
  try { token = localStorage.getItem('lanToken') || ''; } catch { /* optional browser storage */ }
  let x = await send(body, signed, token);
  if (x.status === 401) {
    token = prompt('此设备已启用局域网访问口令，请输入口令：')?.trim();
    if (token) {
      try { localStorage.setItem('lanToken', token); } catch { /* optional browser storage */ }
      x = await send(body, signed, token);
    }
  }
  if (x.status !== 202) throw Error(/[一-龥]/.test(x.responseText) ? x.responseText : `更新请求失败（HTTP ${x.status}）。`);
  progress(100);
  message('固件校验通过，正在重启并确认新版本…');
  await confirmBoot(before, expected);
}

$('upload').addEventListener('submit', async e => {
  e.preventDefault();
  const file = image.files[0], kind = fileKind(file), pin = code.value;
  if (!file || !canInstall(status, kind, pin) || !start()) return;
  try {
    status = await readState();
    if (!canInstall(status, kind, pin)) throw Error('设备尚未就绪，请确认启动状态或重新解锁。');
    const unsigned = kind === 'raw';
    const issue = signedIssue();
    if (!unsigned && issue) throw Error(issue);
    if (!confirm(unsigned ? '确认上传固件？校验通过后打印桥会重启。'
                          : `确认上传签名包 ${fileVersion}？校验通过后打印桥会重启。`)) {
      message('已取消更新。'); return;
    }
    code.value = '';
    const signed = kind === 'signed';
    let expected = signed ? fileVersion : '';
    if (signed && !expected) {
      const header = new TextDecoder().decode(await file.slice(0, 40).arrayBuffer());
      expected = header.startsWith('ESPSIGN1') ? header.slice(8).split('\0')[0] : '';
    }
    if (signed && !expected) throw Error('签名包版本无法识别，请重新选择。');
    await upload(signed ? file : new Blob([pin, file]), signed, status, expected);
  } catch (err) { message(err.message || '更新失败，请检查设备状态后再试。', 'error'); }
  finally { finish(); }
});

$('install').addEventListener('click', async () => {
  const release = offer;
  if (!release || !canInstall(status, 'signed') || !start()) return;
  try {
    status = await readState();
    if (!canInstall(status, 'signed')) throw Error('设备尚未就绪，请等待启动确认或当前更新结束。');
    if (!confirm(`确认下载安装 ${release.version}？更新会重启打印桥。`)) { message('已取消更新。'); return; }
    message('正在下载官方签名包…');
    const data = await onlinePackage(release);
    await upload(data, true, status, release.version);
  } catch (err) { message(err.message || '无法下载或安装，请稍后再试。', 'error'); }
  finally { finish(); }
});

poll();
