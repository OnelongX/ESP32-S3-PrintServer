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
