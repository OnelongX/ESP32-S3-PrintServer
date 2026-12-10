# 云端诊断上传（normal 模式）

设备本来就每 30 秒向 `oneprint.cloud` 轮询并上报状态；现在 cloud 可以按需让设备
**上传一份诊断包**，包含 normal 模式的日志尾部，用于远程排障。

## 设备端

- `src/log_capture.c`：normal 模式启动时安装 `esp_log_set_vprintf` 钩子，
  把最近的日志写入 8 KB 环形缓冲（PSRAM，失败则内部 RAM）；
  debug 模式仍用 `debug.c` 自己的 64 KB 日志环，两者互斥；
- `components/logring`：纯 C 环形缓冲（`host/log_ring_host` 覆盖追写、回绕、
  超大写入、截断、重置）；
- `cloud_control.c` 新增命令：

  ```
  diag <uuid>
  ```

  收到后 `POST /api/v1/control/diagnostics`，请求体：

  ```json
  {
    "id": "<uuid>",
    "version": "0.3.154",
    "uptime": 1234,
    "heap": 123456,
    "rssi": -55,
    "reset": 3,
    "boot": "<16 字节随机启动 id>",
    "printer": {"vid": 1193, "pid": 5997, "mfg": "Canon", "mdl": "...", "cmd": "...", "identity": "<sha256>"},
    "print": "idle",
    "scan": "idle",
    "diagnostics": <USB 诊断环 JSON>,
    "log": "<最近日志，已 JSON 转义>"
  }
  ```

- 限流：10 秒内最多一次；设备忙（打印/扫描）时跳过；不重试；
- 日志只保留最近约 2 KB（转义后仍小于请求体上限），不含 USB 描述符原文、
  序列号、文档内容或密钥。

## 云端接口（已实现于 `server/oneprint-control`）

- 管理员动作 `diagnostics`（`{action:"diagnostics",id:"<device>"}`）创建 `diag` 任务；
- poll 返回 `diag <uuid>`；
- 设备 `POST /api/v1/control/diagnostics`，服务端按 `id` 存 `diagnostic` 表并把任务
  置为 `completed`；
- 目录下发见 `docs/cloud-printer-catalog.md`。

## 原始接口约定（服务端实现前）

1. 在 `/api/v1/control/poll` 的响应里返回一行 `diag <uuid>`；
2. 设备向 `POST /api/v1/control/diagnostics` 上传 JSON（`Bearer` 认证，
   与 poll 相同的 bearer）；
3. 服务端按 `id` 关联到这次请求，返回 2xx 即可；设备不解析响应。

## 限制

- `MODE=debug` 的完整日志/核心转储仍走 debug 服务（8080/2323），不在此通道；
- 日志环是 RAM，重启即丢；崩溃前的内容只有 debug 模式的 RTC 日志能保留；
- 云端服务端不在本仓库，接口以本文档为准。

## 已知问题库（`server/oneprint-control/diagnose.js`）

管理页的“请求诊断”结果旁不再只给原始 JSON，而是按 USB 事件序列 + 机型给出结论：

| 规则 | 触发 | 结论 |
|---|---|---|
| `scan-read-image` | `scan_failed` 且 `label=read_image` | 扫描读图阶段 USB 中断：换短线直插、带供电集线器、150dpi 复测 |
| `scan-startjob` | `scan_failed` 且 `label=StartJob` | 扫描启动写入失败：拔插 USB、换线、查面板错误 |
| `usb-flapping` | `attach>=3` 或 `reconnect>=2` | USB 反复重连：供电/线材问题 |
| `usb-transfer-error` | `transfer` 且 `b=1` | USB 传输错误 |
| `usb-timeout` | `timeout` | USB 超时 |
| `usb-open-failed` | `open_failed` | 接口被占用/无法打开 |
| `no-print` / `no-scan` | `no_print` / `no_scan`、`scan_claim_failed` | 机型接口不支持 |
| `usb-detached` | 未声明且有 `detach` | 打印机掉线 |
| `unsupported-model` | 有 VID:PID 但无驱动 | 记录到云端候选，等待目录/转码 |

规则按顺序匹配，第一条命中即返回；无命中返回 `ok`。原始报告仍保留在“结构化诊断”折叠区。
测试：`server/oneprint-control/diagnose.test.js`。