import test from 'node:test';
import assert from 'node:assert/strict';
import { requestSettings, SettingsError } from '../src/lib/settings.ts';

test('settings retries interrupted reads and a busy response', async (t) => {
  let calls = 0;
  t.mock.method(globalThis, 'fetch', async () => {
    calls++;
    if (calls === 1) throw new TypeError('connection reset');
    if (calls === 2) return Response.json({ error: 'unavailable' }, { status: 503 });
    return Response.json({ enabled: true });
  });
  assert.deepEqual(await requestSettings('/api/settings/access'), { enabled: true });
  assert.equal(calls, 3);
});

test('settings stops after three failed reads', async (t) => {
  let calls = 0;
  t.mock.method(globalThis, 'fetch', async () => { calls++; throw new TypeError('offline'); });
  await assert.rejects(requestSettings('/api/settings/network'), /读取设置时连接中断或超时/);
  assert.equal(calls, 3);
});

test('settings preserves authentication and legacy endpoint errors without retry', async (t) => {
  let calls = 0;
  const replies = [
    Response.json({ error: 'admin_required' }, { status: 403 }),
    new Response('not found', { status: 404 }),
  ];
  t.mock.method(globalThis, 'fetch', async () => { calls++; return replies.shift()!; });
  await assert.rejects(requestSettings('/api/settings/network'), /请先在设备设置中登录管理员账户/);
  await assert.rejects(requestSettings('/api/settings/admin'), (error) => error instanceof SettingsError && error.status === 404);
  assert.equal(calls, 2);
});

test('settings never repeats a write with a lost response or busy reply', async (t) => {
  let calls = 0;
  t.mock.method(globalThis, 'fetch', async () => {
    calls++;
    if (calls === 1) throw new DOMException('timed out', 'TimeoutError');
    return Response.json({ error: 'unavailable' }, { status: 503 });
  });
  const write = { method: 'POST', body: 'synthetic-settings' };
  await assert.rejects(requestSettings('/api/settings/network', write), /保存结果未知/);
  assert.equal(calls, 1);
  await assert.rejects(requestSettings('/api/settings/access', write), /设备正在同步或维护/);
  assert.equal(calls, 2);
});

test('QR lookup retries an explicit 503 but never a lost POST or feedback submission', async (t) => {
  let calls = 0;
  t.mock.method(globalThis, 'fetch', async () => {
    calls++;
    if (calls === 2) return Response.json({ pending: true });
    if (calls === 3) throw new TypeError('lost response');
    return Response.json({error:'busy'}, {status:503});
  });
  const post = (v: string) => requestSettings('/api/settings/cloud', {method:'POST',body:'csrf\nsupport:'+v});
  assert.deepEqual(await post('invite'), {pending:true});
  await assert.rejects(post('read:'+'a'.repeat(32)), SettingsError);
  await assert.rejects(post('feedback:{}'), SettingsError);
  assert.equal(calls, 4);
});

test('settings retries a truncated JSON read', async (t) => {
  let calls = 0;
  t.mock.method(globalThis, 'fetch', async () => ++calls === 1
    ? new Response('{') : Response.json({ mode: 'dhcp' }));
  assert.deepEqual(await requestSettings('/api/settings/network'), { mode: 'dhcp' });
  assert.equal(calls, 2);
});
