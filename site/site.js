'use strict';

const toggle = document.querySelector('.menu-toggle');
const nav = document.querySelector('#site-nav');
const narrow = window.matchMedia('(max-width: 650px)');

function setNav(open) {
  nav.classList.toggle('is-open', open);
  toggle.setAttribute('aria-expanded', String(open));
  toggle.setAttribute('aria-label', open ? '关闭导航' : '打开导航');
}

function syncNav() {
  const restoreFocus = toggle === document.activeElement;
  toggle.hidden = !narrow.matches;
  if (narrow.matches && nav.contains(document.activeElement)) toggle.focus();
  if (!narrow.matches && restoreFocus) nav.querySelector('a').focus();
  setNav(false);
}

nav.dataset.enhanced = 'true';
syncNav();
narrow.addEventListener('change', syncNav);
toggle.addEventListener('click', () => setNav(toggle.getAttribute('aria-expanded') !== 'true'));
nav.addEventListener('click', (event) => {
  if (narrow.matches && event.target.closest('a')) setNav(false);
});
document.addEventListener('keydown', (event) => {
  if (event.key === 'Escape' && toggle.getAttribute('aria-expanded') === 'true') {
    setNav(false);
    toggle.focus();
  }
});

const demo = document.querySelector('#queue-demo');
const [printJob, scanJob] = demo.querySelectorAll('.job');
const play = document.querySelector('#demo-play');
const reset = document.querySelector('#demo-reset');
const message = document.querySelector('#demo-message');
const previewMessage = message.textContent;
let timer;

function setJob(job, state, label) {
  job.dataset.state = state;
  job.querySelector('.job-status').textContent = label;
}

function allowPlay(label) {
  play.removeAttribute('aria-disabled');
  play.querySelector('span').textContent = label;
}

function showPreview(text = previewMessage) {
  demo.dataset.phase = 'print';
  setJob(printJob, 'active', '正在打印');
  setJob(scanJob, 'waiting', '等待中');
  message.textContent = text;
}

play.hidden = false;
play.addEventListener('click', () => {
  if (play.getAttribute('aria-disabled') === 'true') return;
  play.setAttribute('aria-disabled', 'true');
  play.querySelector('span').textContent = '演示中';
  showPreview('正在打印，扫描请求已排队。');
  reset.hidden = false;
  timer = window.setTimeout(() => {
    setJob(printJob, 'done', '已完成');
    setJob(scanJob, 'active', '正在扫描');
    demo.dataset.phase = 'scan';
    message.textContent = '打印完成，设备空闲，扫描自动开始。';
    timer = window.setTimeout(() => {
      setJob(scanJob, 'done', '已完成');
      demo.dataset.phase = 'done';
      message.textContent = '打印和扫描均已完成，无需手动切换。';
      allowPlay('重播演示');
      if (document.activeElement === reset) play.focus();
      reset.hidden = true;
    }, 1900);
  }, 1900);
});

reset.addEventListener('click', () => {
  window.clearTimeout(timer);
  showPreview();
  allowPlay('演示排队');
  play.focus();
  reset.hidden = true;
});

const qrDialog=document.querySelector('#qr-dialog');
for(const button of document.querySelectorAll('.contact .qr')){
  button.addEventListener('click',()=>{
    const contact=button.classList.contains('wechat');
    const preview=document.querySelector('#qr-large');
    preview.className=button.className;
    preview.replaceChildren(button.querySelector('span').cloneNode(true));
    document.querySelector('#qr-title').textContent=contact?'微信联系作者':button.textContent+' · 支持项目';
    qrDialog.querySelector('p').textContent=contact?'用微信扫一扫，或搜索 IamOnelong':'自愿赞赏，请在付款前核对收款人。';
    qrDialog.querySelector('a').href=button.querySelector('img').src;
    qrDialog.showModal();
  });
}
qrDialog.querySelector('button').onclick=()=>qrDialog.close();
const copyWechat=document.querySelector('#copy-wechat');
let copyTimer;
copyWechat.onclick=async()=>{
  const name=copyWechat.querySelector('strong'),status=copyWechat.querySelector('span');
  clearTimeout(copyTimer);
  try{
    await navigator.clipboard.writeText(name.textContent);
    status.textContent='已复制';
  }catch{
    const range=document.createRange();
    range.selectNodeContents(name);
    const selection=window.getSelection();
    selection.removeAllRanges();selection.addRange(range);
    status.textContent='手动复制';
  }
  copyTimer=setTimeout(()=>{status.textContent='复制';},2400);
};
