// Real Headless Google Chrome RTCPeerConnection <-> C webrtc_p2p.c differential test!
import http from 'node:http';
import crypto from 'node:crypto';
import { spawn } from 'node:child_process';

const SIGNAL_URL = 'http://127.0.0.1:19451/offer';
const CHROME_PATH = 'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe';

let resolveResult;
const resultPromise = new Promise((r) => { resolveResult = r; });

const html = `<!doctype html><html><body><script>
(async () => {
  const report = async (obj) => {
    await fetch('/result', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(obj) });
  };
  try {
    const t0 = performance.now();
    const pc = new RTCPeerConnection();
    const dc = pc.createDataChannel('print', { ordered: true });
    dc.binaryType = 'arraybuffer';

    // Generate 1.5 MiB deterministic payload (mix of compressible text + random bytes)
    const totalBytes = 1536 * 1024;
    const payload = new Uint8Array(totalBytes);
    for (let i = 0; i < totalBytes; i++) payload[i] = (i * 31 + (i >> 8) * 17) & 0xff;
    const hashBuf = await crypto.subtle.digest('SHA-256', payload);
    const shaHex = [...new Uint8Array(hashBuf)].map(b => b.toString(16).padStart(2, '0')).join('');

    const doneP = new Promise((resolve, reject) => {
      const to = setTimeout(() => reject(new Error('timeout waiting for dc/done')), 12000);
      dc.onerror = (e) => reject(new Error('dc error'));
      dc.onopen = () => {
        dc.send(JSON.stringify({ op: 'begin', bytes: totalBytes, sha256: shaHex }));
      };
      dc.onmessage = async (ev) => {
        const msg = JSON.parse(ev.data);
        if (msg.op === 'ready') {
          dc.bufferedAmountLowThreshold = 65536;
          for (let off = 0; off < totalBytes; off += 16384) {
            if (dc.bufferedAmount > 131072) {
              await new Promise(r => dc.addEventListener('bufferedamountlow', r, { once: true }));
            }
            dc.send(payload.subarray(off, Math.min(off + 16384, totalBytes)));
          }
        } else if (msg.op === 'done') {
          clearTimeout(to);
          resolve(msg);
        }
      };
    });

    const offer = await pc.createOffer();
    await pc.setLocalDescription(offer);
    await new Promise(r => {
      if (pc.iceGatheringState === 'complete') return r();
      pc.onicegatheringstatechange = () => { if (pc.iceGatheringState === 'complete') r(); };
      setTimeout(r, 400);
    });

    const ansRes = await fetch('/proxy-offer', { method: 'POST', body: pc.localDescription.sdp });
    const answerSdp = await ansRes.text();
    await pc.setRemoteDescription({ type: 'answer', sdp: answerSdp });

    const done = await doneP;
    const elapsedMs = Math.round(performance.now() - t0);
    pc.close();
    await report({ ok: done.state === 'sent' && done.sha256 === shaHex && done.bytes === totalBytes, done, expectedSha: shaHex, elapsedMs });
  } catch (err) {
    await report({ ok: false, error: String(err?.stack || err) });
  }
})();
</script></body></html>`;

const server = http.createServer(async (req, res) => {
  if (req.url === '/') {
    res.writeHead(200, { 'Content-Type': 'text/html' });
    res.end(html);
  } else if (req.url === '/proxy-offer' && req.method === 'POST') {
    const chunks = [];
    for await (const c of req) chunks.push(c);
    const r = await fetch(SIGNAL_URL, { method: 'POST', body: Buffer.concat(chunks) });
    const txt = await r.text();
    res.writeHead(200, { 'Content-Type': 'text/plain' });
    res.end(txt);
  } else if (req.url === '/result' && req.method === 'POST') {
    const chunks = [];
    for await (const c of req) chunks.push(c);
    const data = JSON.parse(Buffer.concat(chunks).toString('utf8'));
    res.writeHead(200);
    res.end('ok');
    resolveResult(data);
  } else {
    res.writeHead(404);
    res.end();
  }
});

await new Promise((r) => server.listen(0, '127.0.0.1', r));
const port = server.address().port;
const chrome = spawn(CHROME_PATH, [
  '--headless=new',
  '--disable-gpu',
  '--no-sandbox',
  '--autoplay-policy=no-user-gesture-required',
  `http://127.0.0.1:${port}/`,
], { stdio: 'ignore' });

const timer = setTimeout(() => resolveResult({ ok: false, error: 'outer timeout' }), 15000);
const res = await resultPromise;
clearTimeout(timer);
chrome.kill();
server.close();
console.log(JSON.stringify(res, null, 2));
process.exit(res.ok ? 0 : 1);
