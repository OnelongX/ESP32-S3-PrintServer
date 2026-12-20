const taskState={queued:'等待设备',dispatched:'已下发 / 待确认',rebooting:'重启中',installed:'升级成功',rolled_back:'已回滚',failed:'失败',applied:'已应用',expired:'未下发 / 已过期',canceled:'已取消',unconfirmed:'结果未确认（超时或撤销授权）',downloaded:'已下载',completed:'已完成'};
const kinds={ota:'固件升级',profile:'驱动适配',dl:'下载固件'};
const activity={idle:'空闲',pending:'等待',held:'暂停',processing:'处理中',completed:'已发送，未确认出纸',canceled:'已取消',aborted:'失败',waiting:'等待',scanning:'扫描中',done:'已完成',failed:'失败'};
const actions={...taskState,...kinds,enroll:'绑定设备',cancel:'取消任务',revoke:'撤销授权',unrevoke:'重新启用'};
const checkLabels={
  not_claimed:'未取得 USB 接口',claimed:'USB 已连接',inconsistent:'USB 上报有冲突',
  unknown:'无判定',family:'已匹配系列',conflict:'证据冲突',unreviewed:'未收录参考',not_selected:'未选驱动',
  insufficient:'协议证据不足',mismatch:'驱动不一致',selected:'选型一致，未收到自检',
  probe_mismatch:'ESP32 测试页输出不符',fixture_pass:'ESP32 测试页指纹通过',software_verified:'软件交叉校验通过',
  not_available:'没有 CUPS 参考',reference_pass:'CUPS 参考输出通过',available:'扫描独立匹配',unavailable:'无扫描后端',
  unverified:'待现场出纸确认',passed:'现场确认出纸正常',failed:'现场报告异常',
};
const checkReasons={snapshot_conflict:'上报和接口记录不一致',identity_conflict:'厂商或型号与 USB 标识冲突',
  protocol_evidence:'设备报告的打印语言不满足此驱动要求',driver_selection:'ESP32 未选中预期驱动',fixture_digest:'固定测试页字节数或摘要不同'};
actions.approve_registration='确认自动登记';
actions.replace_enrollment='换发设备登记码';
actions.admin_password_changed='修改管理员密码';
actions.print_verified='现场确认打印正常'; actions.print_failed='现场报告打印异常';
const adaptationLabels={revoked:'已撤销',no_report:'等待首次上报',stale:'历史快照（离线）',conflict:'需要检查证据冲突',disconnected:'未取得打印接口',paper_failed:'现场打印异常',paper_verified:'现场确认正常',software_verified:'软件交叉校验通过',fixture_verified:'设备测试页校验通过',selected:'驱动已选定，等待自检',unreviewed:'已选驱动，尚无云端参考',protocol_unknown:'打印协议证据不足',unmatched:'尚未匹配驱动'};
const nextSteps={register_again:'如需继续管理，请通过受控登记流程恢复授权。',await_report:'等待设备联网且空闲后重新上报。',review_conflict:'核对 USB 标识、型号、打印语言和选中的驱动；不要仅凭型号强制切换。',check_usb:'检查打印机电源、USB 连接及接口状态。',review_paper:'核对纸面异常及诊断信息。',monitor:'保留当前连接的现场验证记录，更换连接或固件后重新验证。',verify_paper:'请现场确认出纸；软件校验不代表已打印成功。',review_reference:'可补充独立 CUPS 参考，并安排现场验证。',await_probe:'等待设备空闲时完成固定测试页自检。',review_driver:'检查现有驱动和参考库，必要时新增适配。',review_protocol:'核对打印机报告的命令集与厂商驱动资料。'};
const fallbackLabels={not_applicable:'不适用',disabled:'服务器未启用转换',no_reviewed_route:'暂无已审核的转换驱动',consent_required:'需启用设备在线转换；每次作业仍需同意上传',update_required:'需支持连接识别的固件',eligible:'符合转换条件（不代表转换已成功）'};
function driverCheck(card,d){
  const c=d.driverCheck;
  if(!c)return;
  const show=k=>checkLabels[c[k]]||'无判定';
  const details=el('section'); details.className='adaptation'; details.append(el('strong','驱动适配诊断'));
  const info=d.adaptation;
  if(info){
    const badge=el('span',adaptationLabels[info.level]||'待判断');badge.className='adaptation-badge';
    badge.dataset.tone=['paper_failed','conflict'].includes(info.level)?'bad':['paper_verified','software_verified','fixture_verified'].includes(info.level)?'good':'neutral';
    details.append(badge,el('p',nextSteps[info.next]||'待进一步核对。'));
    if(['stale','no_report','revoked'].includes(info.level)){card.append(details);return;}
    if(info.verifiedAt)details.append(el('p','现场确认时间：'+date(info.verifiedAt)));
    details.append(el('p','在线转换：'+(fallbackLabels[info.fallback]||'无判定')));
  }
  details.append(
    el('p',`${show('connection')} · ${show('model')}${c.family?'：'+c.family:''} · ${show('scan')}`),
    el('p',`${show('driver')} · ${show('cups')} · ${show('physical')}`));
  if(d.report)details.append(el('p','当前驱动：'+(d.report.printer.driver||'未匹配')+' · 设备报告语言：'+(d.report.printer.cmd||'未报告')));
  if(c.expected)details.append(el('p',`预期驱动：${c.expected} · ${c.protocol} · 依据：${c.source}`));
  if(c.protocolEvidence==='missing')details.append(el('p','设备未报告打印语言；系列识别或软件校验不能替代协议确认。'));
  if(c.reason && checkReasons[c.reason])details.append(el('p',checkReasons[c.reason]));
  if(d.proof&&['fixture_pass','software_verified'].includes(c.driver)){
    details.append(el('p','现场操作：将工作台打印目标切到 USB，双击桥接器测试页按键，查看纸上图案后再记录。'));
    for(const [verdict,label] of [['passed','确认测试页出纸正常'],['failed','记录现场测试失败']]){
      const b=el('button',label);
      b.onclick=()=>{if(confirm(`确认已在 ${d.id} 上测试，且要${label}？`))
        action({action:'confirm_print',id:d.id,proof:d.proof,verdict});};
      details.append(b);
    }
  }
  card.append(details);
}
const $=id=>document.getElementById(id);
let session=null,epoch=0;
const reads=new Map();
const say=s=>{$('status').textContent=s;};
const date=t=>t?new Date(t).toLocaleString('zh-CN'):'尚未连接';
const el=(tag,text)=>{const e=document.createElement(tag);if(text!==undefined)e.textContent=text;return e;};
const views = {'overview':'设备概览','updates':'更新管理','drivers':'驱动管理','firmware':'固件管理','conversion':'CUPS 转换与适配','history':'操作审计','account':'账户安全'};
const errors={incorrect_login:'账号或密码不正确。',incorrect_current_password:'当前密码不正确。',try_later:'尝试过于频繁，请至少等待 30 秒。',origin_rejected:'请求来源不受信任。请从 OnePrint 官网打开管理台。',invalid_new_password:'新密码需与旧密码不同，至少 12 个字符且不超过 256 字节。',invalid_credentials_input:'请检查账号和密码长度。',login_required:'登录已失效，请重新登录。',password_change_required:'请先设置新密码。',registration_stale:'设备暂未联系，请等待设备重新连上云端后再确认。',registration_missing:'登记请求已过期或已处理，请查看最新的设备列表。',registration_capacity:'已达到登记设备数量上限。'};
function ready(){return session && !session.mustChange;}
function currentView(){
  const m=/^\/control\/([a-z]+)\/?$/.exec(location.pathname);
  const view=m?m[1]:(location.hash.replace(/^#\/?/,'')||'overview');
  return Object.hasOwn(views,view)?view:'overview';
}
function showView(){
  if(!session)return;
  const requested=currentView();
  const view=session.mustChange?'account':Object.hasOwn(views,requested)?requested:'overview';
  if(view!=='overview'){closeDeviceDialog();$('device-add-dialog')?.close();}
  $('view-title').textContent=session.mustChange?'首次登录设置':views[view];
  for(const panel of document.querySelectorAll('[data-panel]'))panel.hidden=panel.dataset.panel!==view;
  if(view==='drivers'){loadCatalogRules();loadPrinters();}
  if(view==='firmware'){loadFirmware();loadHpFirmware();}
  for(const link of document.querySelectorAll('[data-view]')){
    link.hidden=session.mustChange&&link.dataset.view!=='account';
    if(link.dataset.view===view)link.setAttribute('aria-current','page');else link.removeAttribute('aria-current');
  }
}
function useSession(next,message=''){
  openedReports.clear();
  deviceDetails.clear();currentDeviceData=null;devicePage=1;closeDeviceDialog();$('device-add-dialog')?.close();
  epoch++;session=next;
  for(const req of reads.values())req.abort();
  reads.clear();
  for(const key in listPages)delete listPages[key];
  for(const key in listRerenders)delete listRerenders[key];
  for(const id of ['devices-sync','cups-sync'])$(id).textContent='';
  for(const id of ['devices','tasks','audit','target','cups-jobs','cups-candidates','catalog-rules','printers','firmware','hp-firmware'])$(id).replaceChildren();
  for(const id of ['count-devices','count-online','count-tasks'])$(id).textContent='—';
  for(const id of ['login','password-form','enroll','task'])$(id).reset();
  showNewPassword(false);
  $('login-panel').hidden=!!next;$('workspace').hidden=!next;$('sidebar').hidden=!next;
  $('security-title').textContent=next?.mustChange?'设置新密码':'修改密码';
  $('security-intro').textContent=next?.mustChange?'已为你生成随机新密码。可以查看后保存，也可修改；提交前仍需验证初始密码。':'修改后所有管理会话将退出，请使用新密码重新登录。';
  if(next?.mustChange)fillRandomPassword(false);
  showView(); say(message);
  if(ready())refreshView();
}
async function api(path,data,signal){
  const r=await fetch(`/api/v1/control/admin/${path}`,{headers:data?{'Content-Type':'application/json'}:{},method:data?'POST':'GET',body:data?JSON.stringify(data):undefined,cache:'no-store',credentials:'same-origin',signal:signal?AbortSignal.any([signal,AbortSignal.timeout(12000)]):AbortSignal.timeout(12000)});
  const response=await r.json().catch(error=>{if(r.ok)throw error;return {};});
  if(!r.ok){
    const error=Error((Object.hasOwn(errors,response.error)?errors[response.error]:null)||({400:'请求或签名校验未通过',403:'无权限执行此操作',404:'设备未登记或尚未上报',409:'当前状态不允许此操作，或已有进行中的任务'})[r.status]||`请求未完成（${r.status}）`);
    error.code=response.error||(r.status===401&&data===undefined?'login_required':undefined);throw error;
  }
  return response;
}
function reportError(error,e){
  if(e!==epoch)return;
  if(error.code==='login_required')useSession(null,error.message);
  else say(error.message);
}
async function refresh(path,force=false){
  if(!ready())return;
  const previous=reads.get(path);
  if(previous&&!force)return;
  previous?.abort();
  const request=new AbortController();
  reads.set(path,request);
  const requestEpoch=epoch;
  const current=()=>requestEpoch===epoch&&reads.get(path)===request;
  const status=$(path+'-sync');
  try{
    const data=await api(path,undefined,request.signal);
    if(!current())return;
    (path==='devices'?renderDevices:renderCups)(data);
    status.textContent='最近刷新：'+new Date().toLocaleTimeString('zh-CN');
  }catch(error){
    if(!current())return;
    if(error.code==='login_required')reportError(error,requestEpoch);
    else {
      status.textContent=path==='devices'?'设备状态刷新失败，请稍后重试。':'CUPS 状态刷新失败，请稍后重试。';
    }
  }finally{if(current())reads.delete(path);}
}
function refreshView(){
  const view=currentView();
  if(view==='account'||view==='devices')return;
  void refresh(view==='conversion'?'cups':'devices');
}
function printAdvice(j){
  const device=['设备状态未知','打印机在线，出纸未确认','缺纸，请补纸并检查纸盒','设备未选中或离线，请检查电源和连接','设备报错，请查看面板'][j.response];
  const next=['无出纸时核对机型、驱动语言和冷启动固件','检查源文件与打印格式','检查 USB/IP 挂载或扫描占用','检查客户端连接','检查 USB 线缆和打印机面板','任务已取消','核对编码器和可用内存','检查设备回传','核对驱动格式','检查排队和独占客户端','重新连接打印机','检查接口绑定','检查队列容量','检查电脑打印后台服务'][j.result];
  const detail=j.seq==null?'':' · #'+j.seq+' · 接收 '+j.rx+' B · '+['转换状态未知','服务端编码','数据直通'][j.path]+(j.source==='RAW'?' · 等待 '+j.waitMs+' ms':'')+' · '+device;
  return detail+(j.response>=2?'':' · '+next);
}
function jobResult(raw,n){const results=['USB 写入完成，出纸未确认',raw?'空任务':'文档解析失败','设备不可用或被占用','接收中断','USB 写入失败','已取消','编码或资源错误','输出收尾失败','未输出数据','RAW 排队超时','打印机已断开','打印接口恢复失败','队列未接收','等待首字节超时'];return results[n]||'未知';}
function snapshotView(r){
  const box=el('section');
  const state=v=>v?'已监听':'未监听';
  const ago=t=>'采集前 '+Math.max(0,r.uptime-t)+' 秒';
  box.append(el('h3','OnePrint · '+r.version),el('p','USB/IP '+state(r.usbip)+' · IPP '+state(r.ipp)+' · 扫描仪'+(r.scanner?'已识别':'未就绪')+(r.scanning?' · 扫描中':'')+(r.printing?' · 主机打印中':'')));
  for(const p of r.ports)box.append(el('p','USB '+p.usb+' · RAW '+p.raw+' '+state(p.listening)+' · '+['空闲','RAW 占用','本地服务占用','USB/IP 已挂载'][p.owner]+' · 排队 '+p.waiting));
  box.append(el('h3','最近打印 · '+r.jobs.length+' 条'));
  for(const j of r.jobs)box.append(el('p',ago(j.s)+' · USB '+j.usb+' · '+j.source+' · '+jobResult(j.source==='RAW',j.result)+' · '+j.bytes+' 字节'+printAdvice(j)));
  const reasons={selection:'未选择目标',offline:'设备离线',changed:'设备已更换',storage:'临时空间不可用',ok:'完成',cancelled:'取消',deadline:'超时',output:'输出失败',device_timeout:'设备超时',device:'设备错误',empty:'图像为空',rebind:'接口恢复失败',usb:'USB 错误',read_end:'读取中断',scanimage:'扫描后端异常'};
  box.append(el('h3','最近扫描 · '+r.scans.length+' 条'));
  for(const t of r.scans)box.append(el('p',ago(t.s)+' · USB '+t.usb+' · '+reasons[t.reason]+' · 等待 '+t.waitMs+' ms · 采集 '+t.workMs+' ms · 退出码 '+t.exit));
  box.append(el('small','记录按端口保存，重启服务后清空。当前占用情况不能证明之前超时的原因。'));
  return box;
}
const openedReports=new Map();
const deviceDetails=new Map();
const DEVICE_PAGE_SIZE=20;
let currentDeviceData=null, openDeviceId=null, devicePage=1;
function shortDeviceId(id){
  return id.length>18?id.slice(0,18)+'…':id;
}
function deviceNeedsAttention(d){
  const r=d.report;
  return !!d.revoked || d.diagnosis?.severity==='high' ||
    ['paper_failed','conflict'].includes(d.adaptation?.level) ||
    (!!r && (!r.printer.driver || ['aborted','failed'].includes(r.print)));
}
function deviceSummaryRow(d){
  const r=d.report,p=r?.printer||null;
  const row=el('button');row.type='button';row.className='device-row';
  row.dataset.search=[d.id,p?.mfg,p?.mdl,p?.driver,p?.cmd,r?.version,d.diagnosis?.title].filter(Boolean).join(' ').toLowerCase();
  row.dataset.flags=[d.online?'online':'',r?'printer':'empty',deviceNeedsAttention(d)?'attention':''].filter(Boolean).join(' ');
  const dot=el('span');dot.className='device-dot '+(d.revoked?'revoked':d.online?'online':'offline');dot.setAttribute('aria-hidden','true');
  const main=el('span');main.className='device-main';
  const title=el('span',p?.mdl||'未识别设备');title.className='device-title';
  const badges=el('span');badges.className='device-badges';
  const driver=el('span',p?(p.driver||'未匹配驱动'):'无打印机信息');driver.className='device-badge'+(p&&!p.driver?' warn':'');
  badges.append(driver);
  if(r?.print)badges.append(el('span','打印 '+(activity[r.print]||r.print)));
  const meta=el('span',[shortDeviceId(d.id),r?.version?'固件 '+r.version:'','最近上报 '+date(d.seen)].join(' · '));meta.className='device-meta';
  main.append(title,badges,meta);
  const side=el('span');side.className='device-side';
  side.append(el('span',d.revoked?'已撤销':d.online?'在线':'离线'),el('span','查看 ›'));
  row.append(dot,main,side);
  row.onclick=()=>showDeviceDetail(d.id);
  return row;
}
function applyDeviceFilters(){
  if(!$('devices'))return;
  const q=($('device-search')?.value||'').trim().toLowerCase();
  const filter=$('device-filter')?.value||'all';
  const rows=[...$('devices').querySelectorAll('.device-row')];
  const matches=rows.filter(row=>{
    const flags=row.dataset.flags.split(' ');
    return (!q||row.dataset.search.includes(q))&&(filter==='all'||flags.includes(filter));
  });
  const pages=Math.max(1,Math.ceil(matches.length/DEVICE_PAGE_SIZE));
  devicePage=Math.min(Math.max(1,devicePage),pages);
  const start=(devicePage-1)*DEVICE_PAGE_SIZE;
  const pageRows=new Set(matches.slice(start,start+DEVICE_PAGE_SIZE));
  for(const row of rows)row.hidden=!pageRows.has(row);
  const count=$('device-visible-count');
  if(count)count.textContent=!currentDeviceData?'':matches.length?
    `显示 ${start+1}–${start+pageRows.size} / ${matches.length} 匹配（共 ${currentDeviceData.devices.length} 台）`:
    `显示 0 / ${currentDeviceData.devices.length} 台`;
  const noMatch=$('device-no-match');
  if(noMatch)noMatch.hidden=!currentDeviceData||!matches.length||!currentDeviceData.devices.length;
  const pager=$('device-pagination');
  if(pager){
    pager.replaceChildren();
    if(matches.length>DEVICE_PAGE_SIZE){
      const prev=el('button','上一页');prev.type='button';prev.className='secondary';prev.disabled=devicePage===1;
      prev.onclick=()=>{devicePage--;applyDeviceFilters();};
      const next=el('button','下一页');next.type='button';next.className='secondary';next.disabled=devicePage===pages;
      next.onclick=()=>{devicePage++;applyDeviceFilters();};
      pager.append(prev,el('span',`第 ${devicePage} / ${pages} 页`),next);
    }
  }
}
function renderDeviceDialog(){
  const dialog=$('device-dialog'),body=$('device-dialog-body');
  const d=currentDeviceData?.devices.find(x=>x.id===openDeviceId);
  const detail=deviceDetails.get(openDeviceId);
  if(!dialog||!body||!d||!detail){if(dialog?.open)dialog.close();openDeviceId=null;return;}
  $('device-dialog-subtitle').textContent=d.id;
  const top=body.scrollTop;
  body.replaceChildren(detail);
  body.scrollTop=top;
}
function showDeviceDetail(id){
  openDeviceId=id;
  renderDeviceDialog();
  const dialog=$('device-dialog');
  if(dialog&&!dialog.open)dialog.showModal();
}
function closeDeviceDialog(){
  const dialog=$('device-dialog');
  if(dialog?.open)dialog.close();
  openDeviceId=null;
}
const LIST_PAGE_SIZE=20, listPages={}, listRerenders={};
function pagedList(key,items,renderSlice,{box,pager,empty='暂无数据。'}={}){
  const elBox=$(box),elPager=pager?$(pager):null;
  if(!elBox)return;
  const pages=Math.max(1,Math.ceil(items.length/LIST_PAGE_SIZE));
  const page=Math.min(Math.max(1,Number(listPages[key])||1),pages);
  listPages[key]=page;
  const start=(page-1)*LIST_PAGE_SIZE;
  elBox.replaceChildren();
  if(!items.length){elBox.append(el('p',empty));elPager?.replaceChildren();return;}
  renderSlice(items.slice(start,start+LIST_PAGE_SIZE),elBox);
  if(!elPager)return;
  elPager.replaceChildren();
  if(items.length>LIST_PAGE_SIZE){
    const prev=el('button','上一页');prev.type='button';prev.className='secondary';prev.disabled=page===1;
    prev.onclick=()=>{listPages[key]=page-1;listRerenders[key]();};
    const next=el('button','下一页');next.type='button';next.className='secondary';next.disabled=page===pages;
    next.onclick=()=>{listPages[key]=page+1;listRerenders[key]();};
    elPager.append(prev,el('span',`第 ${page} / ${pages} 页 · 共 ${items.length} 条`),next);
  }
  listRerenders[key]=()=>pagedList(key,items,renderSlice,{box,pager,empty});
}
function renderDevices(data){
  for(const [device,entry] of openedReports)
    if(!data.devices.some(d=>d.id===device&&d.diagnostic?.id===entry.id))openedReports.delete(device);
  deviceDetails.clear();currentDeviceData=data;
  const current=$('target').value;
  $('devices').replaceChildren();$('target').replaceChildren();
  $('count-devices').textContent=data.devices.length;
  $('count-online').textContent=data.devices.filter(d=>d.online).length;
  $('count-tasks').textContent=data.tasks.filter(t=>['queued','dispatched','rebooting'].includes(t.state)).length;
  if(!data.devices.length)$('devices').append(el('p','暂无已登记设备。'));
  for(const d of data.devices){
    const a=el('article');a.append(el('h3',`${d.id} · ${d.revoked?'已撤销':d.online?'在线':'离线 / 暂无上报'}`));
    a.append(el('p',`最近上报：${date(d.seen)}`));
    if(d.lanIp) a.append(el('p','最近上报的局域网 IP · '+d.lanIp+(d.online?'':'（设备离线）')));
    const r=d.report;
    if(r){
      const events=r.diagnostics?.events||[];
      const driver=events.find(e=>e.kind==='driver' && !/^(qpdl_|brother_)/.test(e.label));
      if(r.version.includes('r6830') && driver){
        const states={offline:'未连接',unmatched:'未匹配',pending:'待加载',selected:'已选择，按任务加载',loaded:'已加载'};
        a.append(el('p','USB '+driver.a+' · '+(driver.b?'规则 v'+driver.b:'无云端规则')+' · 编码器'+(states[driver.label]||'未知')));
        const builtin=events.find(e=>e.kind==='driver' && e.a===driver.a && /^brother_(pass|fail|pending|running)$/.test(e.label));
        if(builtin){
          const checks={brother_pass:'离线自检通过，实际出纸待验证',brother_fail:'离线自检失败，请核查设备资源和固件',brother_pending:'等待空闲时自检',brother_running:'自检中'};
          a.append(el('p','Brother 内置编码器 · '+builtin.b+' dpi · '+checks[builtin.label]));
        }
        const reject=events.find(e=>e.kind==='driver' && e.a===driver.a && e.label==='qpdl_reject');
        if(reject)a.append(el('p','新规则 v'+reject.b+' 离线渲染失败，未覆盖原配置。'));
        const check=events.find(e=>e.kind==='driver' && e.a===driver.a && e.b===driver.b && ['qpdl_pass','qpdl_fail'].includes(e.label));
        if(check && driver.b)a.append(el('p',check.label==='qpdl_pass'?'SPL2 离线渲染通过 · 600 dpi · 仍需实机确认出纸':'离线渲染失败，缓存规则未启用，已回退内置驱动。'));
        const job=events.find(e=>(e.kind==='raw_result' && e.label==='raw-usb'+driver.a)||(e.kind==='host' && e.label==='ipp-usb'+driver.a));
        if(job){
          const raw=job.kind==='raw_result';
          
          const trace=events.find(e=>e.kind==='transfer' && e.s===job.s &&
            (raw?e.label==='raw-usb'+driver.a:['direct-usb'+driver.a,'render-usb'+driver.a].includes(e.label)));
          const route=raw?'RAW 直通':trace?.label.startsWith('render-')?'IPP 编码器转换':trace?'IPP 打印数据直通':'IPP';
          a.append(el('p','该端口最近一次 '+route+' · '+jobResult(raw,job.a)+' · 上报前约 '+Math.max(0,r.uptime-job.s)+' 秒'));
          a.append(el('p',(trace?'接收 '+trace.a+' 字节 · ':'')+'USB 写入 '+job.b+' 字节'+(trace&&raw?' · 排队 '+trace.b+' ms':'')));
          if(raw && job.a===13)a.append(el('p','连接后 60 秒无数据，请检查电脑打印队列和端口设置。'));
          else if(raw || trace?.label.startsWith('direct-'))a.append(el('p','该任务使用电脑生成的打印数据，未经过设备端编码器。'));
          else if(trace && job.a===0 && job.b>0)a.append(el('p','该任务已完成转换和写入。是否实际出纸需现场核实。'));
        }else a.append(el('p','本次服务启动后该端口暂无 RAW / IPP 结果'));
      }
      a.append(el('p',`固件 ${r.version}（${r.otaValid?'已确认':'未确认'}） | ${r.printer.vid.toString(16).padStart(4,'0')}:${r.printer.pid.toString(16).padStart(4,'0')} ${r.printer.mdl} | ${r.printer.driver||'未匹配'}`));
      if(r.version.includes('-r6830-'))a.append(el('p','打印 '+(r.print==='held'?'USB/IP 占用':activity[r.print])+' · 扫描 '+activity[r.scan]));
      else a.append(el('p',`WiFi ${r.rssi} dBm · 可用内存 ${Math.round(r.heap/1024)} KiB · 打印 ${activity[r.print]||'—'} · 扫描 ${activity[r.scan]||'—'}`));
      a.append(el('p',`远程升级：${r.allowOta?'允许':'未授权'} · 适配配置：${r.allowProfile?'允许':'未授权'}`));
      if(r.firmware){
        const f=r.firmware;
        const stage={idle:f.needs?'等待固件':'已检测到运行固件',queued:'排队中',uploading:'正在下发',checking:'确认中',ready:'版本已确认',compat_ready:'兼容模式已放行，版本未确认',sent_unconfirmed:'已发送，等待确认',failed:'下发失败'};
        const path={none:'暂无传输记录',fresh:'实时身份',cached:'本次连接缓存身份',descriptor:'USB 描述符'};
        const reason={timeout:'读取超时',memory:'内存不足',conflict:'型号冲突',identity:'身份读取失败',interrupted:'传输中断',unconfirmed:'就绪未确认',other:'请查看设备诊断'};
        a.append(el('p',['冷启动固件',stage[f.stage],path[f.path],f.bytes+' 字节',reason[f.error],'实际出纸需现场确认'].filter(Boolean).join(' · ')));
      }
      driverCheck(a,d);
      const details=el('details');details.append(el('summary','查看结构化诊断与完整匹配信息'),el('pre',JSON.stringify(r,null,2)));a.append(details);
    }
    if(!r)driverCheck(a,d);
    if(!d.revoked){
      if(r){const opt=el('option',d.id);opt.value=d.id;$('target').append(opt);}
      const pending=data.tasks.find(t=>t.device===d.id&&t.kind==='diag'&&['queued','dispatched'].includes(t.state));
      const diag=el('button',pending?'诊断 · '+taskState[pending.state]:'请求诊断');diag.disabled=!!pending;diag.onclick=()=>{if(confirm(`请求 ${d.id} 上传一份诊断（含最近日志）？`))action({action:'diagnostics',id:d.id});};a.append(diag);
      const b=el('button','撤销授权');b.onclick=()=>{if(confirm(`撤销 ${d.id}？已执行的维护操作不会自动恢复。`))action({action:'revoke',id:d.id});};a.append(b);
    }else{
      const b=el('button','重新启用');b.onclick=()=>{if(confirm(`重新启用 ${d.id}？设备会按原凭据恢复轮询。`))action({action:'unrevoke',id:d.id});};a.append(b);
    }
    const del=el('button','删除');del.type='button';
    del.onclick=async()=>{
      if(!confirm(`删除设备记录 ${d.id}？只删除云端记录，不影响设备本身。`))return;
      if(await action({action:'delete',id:d.id}))refresh('devices',true);
    };
    a.append(del);
    if(d.diagnosis){
      const sec=el('section');sec.className='adaptation';
      const badge=el('span',d.diagnosis.severity==='ok'?'正常':'需处理');badge.className='adaptation-badge';
      badge.dataset.tone=d.diagnosis.severity==='ok'?'good':d.diagnosis.severity==='high'?'bad':'neutral';
      sec.append(el('strong','已知问题诊断'),badge,el('p',d.diagnosis.title));
      for(const step of d.diagnosis.steps)sec.append(el('p','· '+step));
      a.append(sec);
    }
    if(d.diagnostic){
      const sec=el('section');sec.className='adaptation';
      sec.append(el('strong','最近诊断'),el('p','上传时间：'+date(d.diagnostic.created)));
      const b=el('button','查看诊断内容'),save=el('button','导出 JSON'),panel=el('div');
      if(openedReports.has(d.id))panel.append(openedReports.get(d.id).node);
      async function showSnapshot(download){
        try {
          const r=await fetch('/api/v1/control/admin/diagnostic?id='+encodeURIComponent(d.diagnostic.id));
          if(!r.ok)throw new Error('HTTP '+r.status);
          const data=await r.json();
          if(data.device!==d.id || !sec.isConnected)return;
          const body=JSON.parse(data.body);
          if(download){
            const link=el('a');
            link.href=URL.createObjectURL(new Blob([JSON.stringify({...data,body},null,2)],{type:'application/json'}));
            link.download='OnePrint-'+data.id+'.json';link.click();
            setTimeout(()=>URL.revokeObjectURL(link.href),30000);
          }else{
            const node=body.schema==='r6830-v1'?snapshotView(body):el('pre',JSON.stringify(body,null,2));
            openedReports.set(d.id,{id:data.id,node});panel.replaceChildren(node);
          }
        } catch(error) {
          alert('读取诊断失败：'+error.message);
        }
      };
      b.onclick=()=>showSnapshot(false);save.onclick=()=>showSnapshot(true);
      sec.append(b,save,panel);
      a.append(sec);
    }
    deviceDetails.set(d.id,a);
    $('devices').append(deviceSummaryRow(d));
  }
  if([...$('target').options].some(o=>o.value===current))$('target').value=current;
  pagedList('tasks',data.tasks,(slice,box)=>{
    for(const t of slice){
      const row=el('article');row.append(el('strong',`${t.device} · ${kinds[t.kind]||t.kind}`),el('p',`${taskState[t.state]||t.state} · 创建 ${date(t.created)}`),el('p',`任务编号：${t.id}`));
      if(t.state==='queued'){const b=el('button','取消等待中的任务');b.onclick=()=>{if(confirm(`取消 ${t.device} 尚未下发的任务？`))action({action:'cancel',id:t.device,task:t.id});};row.append(b);}
      box.append(row);
    }
  },{box:'tasks',pager:'tasks-pagination',empty:'暂无任务'});
  pagedList('audit',data.audit,(slice,box)=>{
    for(const a of slice)box.append(el('p',`${date(a.at)} · ${actions[a.action]||a.action} · ${a.device}`));
  },{box:'audit',pager:'audit-pagination',empty:'暂无操作记录。'});
  if(openDeviceId){
    if(deviceDetails.has(openDeviceId))renderDeviceDialog();
    else closeDeviceDialog();
  }
  applyDeviceFilters();
}
const cupsFailures={invalid_pdf:'PDF 格式或大小不符合要求，请重新生成打印作业（上限 2 MiB）。',upload_interrupted:'上传中断，请检查网络连接。',connection_changed:'设备连接或转换参考发生变化，请刷新设备状态后再操作。',client_disconnected:'请求连接已断开，转换结果不再交付。',worker_unavailable:'转换服务无法连接，请检查后台 CUPS 服务。',worker_busy:'转换服务正在处理其他作业，请稍后再试。',reference_mismatch:'转换驱动参考与后台 PPD 不一致，请核对版本。',worker_rejected:'后台未提供指定转换驱动，请检查部署配置。',worker_timeout:'后台转换等待超时，请检查服务状态。',worker_failed:'后台转换未完成，请检查转换服务及驱动。',output_invalid:'转换输出未通过格式或长度检查，已阻止发送。',server_interrupted:'服务重启时作业未完成，未确认转换结果。'};
function renderCups(cups){
  const state={converting:'转换中',converted:'已转换，等待 USB 确认',conversion_failed:'转换失败',usb_sent:'已发送至 USB，未确认出纸',usb_unconfirmed:'USB 发送未确认',paper_verified:'现场确认出纸',paper_failed:'现场确认失败'};
  pagedList('cups-jobs',cups.jobs,(slice,box)=>{
    for(const j of slice){
      const row=el('article');row.append(el('strong',`${j.device} · ${j.driver}`),el('p',`${state[j.state]||'未确认'} · ${date(j.at)}`));
      row.append(el('p','作业编号：'+j.id));
      if(j.state==='conversion_failed'){
        const message=el('p','失败原因：'+(Object.hasOwn(cupsFailures,j.failure)?cupsFailures[j.failure]:'旧记录或未分类原因，请查看设备状态。'));
        message.className='conversion-error';row.append(message);
      }
      if(j.state==='usb_sent')for(const [verdict,label] of [['passed','确认出纸正常'],['failed','记录出纸异常']]){
        const b=el('button',label);b.onclick=()=>{if(confirm(`确认已在现场核对本次出纸，要${label}？`))action({action:'confirm_cups_print',id:j.device,job:j.id,verdict},'cups');};row.append(b);
      }
      box.append(row);
    }
  },{box:'cups-jobs',pager:'cups-jobs-pagination',empty:'暂无在线转换作业。'});
  pagedList('cups-candidates',cups.candidates,(slice,box)=>{
    for(const c of slice){
      const row=el('article'), profile=cups.profiles.find(p=>p.identity===c.identity);
      row.append(el('strong',`${c.vid.toString(16).padStart(4,'0')}:${c.pid.toString(16).padStart(4,'0')} ${c.mfg} ${c.mdl}`),
        el('p',`语言：${c.cmd||'未报告'} · 转换成功 ${c.conversions} 次 · ${checkLabels[c.physical]||'待验证'}`),el('code',c.identity));
      if(profile){
        row.append(el('p',`已发布签名配置 r${profile.revision}；已授权的兼容设备将在空闲时自动应用。`));
        const b=el('button','停止下发此配置');b.onclick=()=>{
          if(confirm('停止继续下发？已缓存的设备需另行恢复。'))action({action:'withdraw_cups_profile',id:c.identity},'cups');
        };row.append(b);
      }
      if(c.physical==='passed'&&c.vid===0x04a9&&c.pid===0x183b&&!c.cmd){
        const b=el('button','发布已签名的本地配置');b.onclick=()=>{
          const wire=prompt('粘贴离线签发的 OPP1 配置（216 位十六进制）');
          if(wire)action({action:'approve_cups_profile',id:c.identity,wire:wire.trim()},'cups');
        };row.append(b);
      }
      box.append(row);
    }
  },{box:'cups-candidates',pager:'cups-candidates-pagination',empty:'暂无未匹配型号。'});
}
async function action(data,path='devices',reload=true){
  if(!ready())return false;
  const e=epoch;
  try{await api('action',data);if(e!==epoch)return false;say('操作成功。');if(reload)await refresh(path,true);return e===epoch;}
  catch(err){reportError(err,e);return false;}
}
function submit(id,fn){
  const form=$(id), button=form.querySelector('button[type="submit"]');
  form.onsubmit=async ev=>{
    ev.preventDefault();if(button.disabled)return;
    const e=epoch;button.disabled=true;
    try{await fn(e);}catch(err){reportError(err,e);}finally{button.disabled=false;}
  };
}
submit('login',async e=>{
  const data={username:$('username').value.trim(),password:$('password').value};
  $('password').value='';
  const result=await api('login',data);
  if(e===epoch)useSession(result,result.mustChange?'请先保存随机密码，或改成自己的密码。':'');
});
function showNewPassword(show){
  for(const id of ['new-password','confirm-password'])$(id).type=show?'text':'password';
  $('show-password').setAttribute('aria-pressed',String(show));
  $('show-password').textContent=show?'隐藏新密码':'显示新密码';
}
$('show-password').onclick=()=>showNewPassword($('new-password').type==='password');
function fillRandomPassword(reveal){
  const raw=crypto.getRandomValues(new Uint8Array(24));
  const password=btoa(String.fromCharCode(...raw)).replaceAll('+','-').replaceAll('/','_');
  $('new-password').value=$('confirm-password').value=password;
  showNewPassword(reveal);
}
$('generate-password').onclick=()=>{
  if(!session)return;
  fillRandomPassword(true);
  say('已随机生成新密码。请先保存到密码管理器，再点击“保存新密码”。也可自行修改。');
};
submit('password-form',async e=>{
  if(!session)return;
  const newPassword=$('new-password').value;
  if(newPassword!==$('confirm-password').value){say('两次输入的新密码不一致。');return;}
  const data={currentPassword:$('current-password').value,newPassword};
  showNewPassword(false);
  await api('password',data);
  if(e===epoch){history.replaceState(null,'',location.pathname);useSession(null,'密码已修改，请用新密码重新登录。');}
});
$('logout').onclick=async()=>{
  const e=epoch;$('logout').disabled=true;
  try{await api('logout',{});if(e===epoch)useSession(null,'已退出登录。');}
  catch(err){reportError(err,e);}finally{$('logout').disabled=false;}
};
document.addEventListener('click',e=>{
  const link=e.target.closest?.('[data-view]');
  if(!link||e.button!==0||e.metaKey||e.ctrlKey||e.shiftKey)return;
  e.preventDefault();
  history.pushState(null,'',link.getAttribute('href'));
  showView();refreshView();
});
window.addEventListener('popstate',()=>{showView();refreshView();});
window.addEventListener('hashchange',()=>{showView();refreshView();});
$('refresh').onclick=()=>refresh('devices',true);
$('refresh-cups').onclick=()=>refresh('cups',true);
$('device-dialog-close').onclick=closeDeviceDialog;
$('device-dialog').addEventListener('close',()=>{openDeviceId=null;});
$('device-dialog').addEventListener('click',event=>{if(event.target===$('device-dialog'))closeDeviceDialog();});
$('device-search').addEventListener('input',()=>{devicePage=1;applyDeviceFilters();});
$('device-filter').addEventListener('change',()=>{devicePage=1;applyDeviceFilters();});
const deviceAddDialog=$('device-add-dialog');
$('open-device-add').onclick=()=>{deviceAddDialog.showModal();$('device').focus();};
$('device-add-close').onclick=()=>deviceAddDialog.close();
deviceAddDialog.addEventListener('click',event=>{if(event.target===deviceAddDialog)deviceAddDialog.close();});
submit('enroll',async ()=>{
  const id=$('device').value, replace=$('replace-enrollment').checked;
  if(replace&&!confirm(`确定使用新登记码绑定 ${id}？旧登记与尚未执行的任务将失效。`))return;
  if(await action({action:replace?'replace_enrollment':'enroll',id,enrollment:$('enrollment').value.trim()})){
    $('enroll').reset();
    deviceAddDialog.close();
  }
});
$('task').onsubmit=async e=>{e.preventDefault();const kind=$('kind').value,id=$('target').value,p=$('payload').value.trim();if(!id||!confirm(`确认向 ${id} 下发维护任务？`))return;if(await action({action:kind,id,[kind==='profile'?'wire':'sha256']:p}))$('payload').value='';};
$('catalog').onsubmit=async e=>{e.preventDefault();const wire=$('catalog-wire').value.trim();if(!wire||!confirm('发布新目录？设备会在下次轮询时更新。'))return;if(await action({action:'publish_catalog',id:'catalog',wire}))$('catalog-wire').value='';};
$('catalog-compose').onsubmit=async e=>{
  e.preventDefault();
  const version=Number($('catalog-version').value);
  const entries=$('catalog-entries').value.split('\n').map(s=>s.trim()).filter(Boolean).map(line=>{
    const part=line.split(':');
    if(part.length!==6)return null;
    const [vid,pid,id,mfg,mdl,cmd]=part;
    return {vid,pid,id,mfg,mdl,cmd};
  });
  if(!entries.length||entries.some(x=>!x)){say('条目格式应为 vid:pid:driver:mfg:mdl:cmd');return;}
  try{
    const r=await api('action',{action:'compose_catalog',id:'catalog',version,entries});
    $('catalog-payload').value=r.payload;
    $('catalog-payload').select?.();
    say(`载荷 ${r.bytes} 字节、${r.count} 条；用 tools/sign_printer_catalog.py --payload 签名后粘贴到下方发布。`);
  }catch(err){reportError(err,epoch);}
};
$('firmware-upload').onsubmit=async e=>{
  e.preventDefault();
  const file=$('firmware-file').files[0];
  if(!file||!confirm(`上传 ${file.name} 到固件管理？`))return;
  try{
    const res=await fetch('/api/v1/control/admin/firmware',{method:'POST',
      headers:{'Content-Type':'application/octet-stream'},body:await file.arrayBuffer(),credentials:'same-origin'});
    const data=await res.json().catch(()=>({}));
    if(!res.ok){
      const why={invalid_firmware:'固件签名校验未通过',too_large:'文件太大（上限 20 MB）',content_type:'文件类型不正确'}[data.error]||`上传失败（${res.status}）`;
      throw Error(why);
    }
    say(`已上传 ${data.version}（${data.sha256.slice(0,12)}…）`);
    $('firmware-upload').reset();
    loadFirmware();
  }catch(err){reportError(err,epoch);}
};
async function loadHpFirmware(){
  try{
    const r=await api('hp_firmware');
    pagedList('hp-firmware',r.files,(slice,box)=>{
      for(const f of slice){
        const row=el('div');row.className='rule';
        const meta=el('span',`${(f.size/1024).toFixed(0)} KB · ${f.sha256.slice(0,16)}…`);meta.className='meta';
        const dl=el('a','下载');dl.className='button';dl.href='/api/v1/control/admin/hp_firmware/'+f.sha256;dl.setAttribute('download',f.name);
        const short=f.name.length>24?f.name.slice(0,12)+'…'+f.name.slice(-4):f.name;
        const nameEl=el('code',short);nameEl.title=f.name;
        row.append(nameEl,meta,dl);
        box.append(row);
      }
    },{box:'hp-firmware',pager:'hp-firmware-pagination',empty:'暂未找到 HP 固件（/hp 挂载为空）。'});
  }catch(err){reportError(err,epoch);}
}
async function loadFirmware(){
  try{
    const r=await api('firmware');
    pagedList('firmware',r.firmware,(slice,box)=>{
      for(const f of slice){
        const row=el('div');row.className='rule';
        const meta=el('span',`${(f.size/1024/1024).toFixed(2)} MB · ${new Date(f.at).toLocaleString()} · ${f.sha.slice(0,16)}…`);
        meta.className='meta';
        const label=(f.version||'').replace(/[^\x20-\x7e]/g,'').trim()||('固件 '+f.sha.slice(0,8));
        const dl=el('a','下载');dl.className='button';dl.href='/ota/v1/esp32s3-n16r8/'+f.sha+'.espota';dl.setAttribute('download','');
        const del=el('button','删除');del.type='button';
        del.onclick=async()=>{
          if(!confirm(`删除固件 ${label}？此操作不可撤销。`))return;
          if(await action({action:'firmware_delete',id:'firmware',sha256:f.sha}))loadFirmware();
        };
        const actions=el('div');actions.style.display='flex';actions.style.gap='8px';actions.append(dl,del);
        row.append(el('code',label),meta,actions);
        box.append(row);
      }
    },{box:'firmware',pager:'firmware-pagination',empty:'暂无已发布固件。'});
  }catch(err){reportError(err,epoch);}
}
async function loadPrinters(){
  try{
    const r=await api('printers');
    pagedList('printers',r.printers,(slice,box)=>{
      const table=el('table');table.className='printers';
      const head=el('tr');
      for(const h of ['厂商','型号','VID:PID','指令集','驱动','设备数'])head.append(el('th',h));
      table.append(head);
      for(const p of slice){
        const tr=el('tr');
        const vp=`${p.vid.toString(16).padStart(4,'0')}:${p.pid.toString(16).padStart(4,'0')}`;
        for(const v of [p.mfg||'—',p.mdl||'—',vp,p.cmd||'—',p.driver||'（待兼容）',String(p.devices)])tr.append(el('td',v));
        table.append(tr);
      }
      box.append(table);
    },{box:'printers',pager:'printers-pagination',empty:'暂无设备上报打印机。'});
  }catch(err){reportError(err,epoch);}
}
async function loadCatalogRules(){
  try{
    const r=await api('catalog_rules');
    pagedList('catalog-rules',r.rules,(slice,box)=>{
      for(const rule of slice){
        const vp=`${rule.vid.toString(16).padStart(4,'0')}:${rule.pid.toString(16).padStart(4,'0')}`;
        const row=el('div');row.className='rule';
        const meta=el('span',`${rule.driver} · ${rule.mfg} ${rule.mdl} ${rule.cmd}`.trimEnd());
        meta.className='meta';
        row.append(el('code',vp),meta);
        const del=el('button','删除');del.type='button';
        del.onclick=async()=>{
          if(!confirm(`删除 ${vp} 的规则？`))return;
          if(await action({action:'catalog_rule',id:'catalog',op:'delete',rule:{vid:rule.vid.toString(16),pid:rule.pid.toString(16)}}))loadCatalogRules();
        };
        row.append(del);box.append(row);
      }
    },{box:'catalog-rules',pager:'catalog-rules-pagination',empty:'暂未添加规则。'});
  }catch(err){reportError(err,epoch);}
}
$('catalog-rule-add').onsubmit=async e=>{
  e.preventDefault();
  const rule={vid:$('rule-vid').value.trim(),pid:$('rule-pid').value.trim(),driver:$('rule-driver').value.trim(),
              mfg:$('rule-mfg').value.trim(),mdl:$('rule-mdl').value.trim(),cmd:$('rule-cmd').value.trim()};
  if(await action({action:'catalog_rule',id:'catalog',op:'add',rule})){$('catalog-rule-add').reset();loadCatalogRules();}
};
loadCatalogRules();
try{useSession(await api('session'));}catch(e){useSession(null,e.code==='login_required'?'':e.message);}

setInterval(()=>{if(['overview','updates','conversion'].includes(currentView()))refreshView();},10000);
