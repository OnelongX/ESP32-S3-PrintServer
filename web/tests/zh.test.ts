import { test } from 'node:test';
import assert from 'node:assert/strict';
import { statusText } from '../src/lib/ipp.ts';
import { displayError, printerMessage, printerReason, scanError, scanPhase, scanResponse, scanResponseCanceled } from '../src/lib/zh.ts';

test('translate device tokens without leaking unmapped English status text', () => {
  assert.equal(scanPhase('StartJob'), '初始化扫描作业');
  assert.equal(scanPhase('brother_read'), '读取图像');
  assert.equal(scanError('timeout'), '等待扫描仪超时');
  assert.equal(scanPhase('toString'), '未知阶段');
  assert.equal(printerMessage('Out of paper'), '缺纸');
  assert.equal(printerReason('media-jam-error'), '卡纸');
  assert.equal(scanResponse('A scan is already running', 409), '已有扫描作业正在进行');
  assert.equal(scanResponse('Some future error', 503), '扫描请求失败（HTTP 503）');
  assert.equal(statusText({ status: 0x0507, attrs: { 'status-message': ['Printer is busy'] } }), '打印机忙');
  assert.equal(statusText({ status: 0x0504, attrs: { 'status-message': ['Future driver error'] } }), '打印机报告故障');
  assert.equal(displayError(new TypeError('Failed to fetch'), '请重试'), '连接中断，请检查网络后重试');
});

test('only the explicit queue cancellation is treated as a normal cancellation', () => {
  assert.equal(scanResponseCanceled('Queued scan canceled\n', 503), true);
  assert.equal(scanResponseCanceled('Scan queue full, timed out or device unavailable', 503), false);
  assert.equal(scanResponseCanceled('Queued scan canceled', 500), false);
});
