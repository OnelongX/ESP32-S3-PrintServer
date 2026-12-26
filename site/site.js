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
