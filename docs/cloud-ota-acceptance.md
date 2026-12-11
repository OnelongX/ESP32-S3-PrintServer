# 云端 OTA 真机验收步骤

前置（缺一不可）：

1. 云端已部署本次修复（`validReport` 接受 `catalog`、目录路由 `/catalog/v1/`、诊断展示）；
2. 设备固件 0.3.157 或更高（USB/IP 构建也启动云链路）；
3. 设备在云端已注册且状态为 `approved`，权限包含 OTA（scope bit 2，`flags & 2`）。

## 一、恢复被撤销的设备

设备 `/api/settings/cloud` 若显示 `registration=revoked`：

1. 管理台对该设备执行“重新登记/替换登记”（`replace_enrollment`），
   或删除后重新 `enroll`；
2. 等待设备日志出现新的 poll；确认 `registration=approved`、`online=true`。

## 二、准备新固件

1. 构建并签名一个更高版本（如 0.3.158）的 `.espota`；
2. 放到服务端 `dataDir/ota/esp32s3-n16r8/<sha256>.espota`；
3. 记录 sha256、大小、版本号。

## 三、创建 OTA 任务

管理页维护任务里选“指定签名 OTA”，填 sha256；或调用：

```
POST /api/v1/control/admin/action
{"action":"ota","id":"<device>","sha256":"<sha256>"}
```

## 四、观察

设备侧（`/api/settings/cloud`、`/update/status`）：

- poll 返回 `ota <id> <sha256> <size> <version>`；
- 设备下载（`OTA_HOST/ota/v1/...`）、校验 SHA + 签名；
- 切换到另一 slot、重启、健康确认；
- `/update/status` 显示新版本、`valid`。

云端（管理页任务记录）：

- 任务 `dispatched` → 设备回执 → `installed`；
- 若设备回滚：`rolled_back`。

## 五、回滚验收（必做一次）

用健康确认会失败的包（或 QEMU 的 `--cloud-rollback` 路径）验证：

- 设备重启后回到旧 slot；
- `/update/status` 仍是旧版本、`valid`；
- 任务状态 `rolled_back`，不是 `installed`。

## 六、记录

- 下载耗时（跨新加坡链路的实际速度）；
- 失败时的状态码（401/404/409/413）；
- 设备端日志环里的 `cloud` 行；
- 是否需要把超时从 60 秒放宽。

## 已知注意点

- 设备不跟随 302，OTA 域名必须 CNAME/同域；
- 证书必须是公共 CA；
- 同版本不能重复安装（服务端 `newer()` 会拒绝）；
- 被撤销的设备任何云操作都会 410，先恢复登记。

## 七、重新登记被撤销的设备（管理台步骤）

设备侧 `/api/settings/cloud` 显示 `registration=revoked` 时：

1. 打开设备网页 → 设置 → 云服务；
2. 关闭再开启云（或点“重新授权/轮换”），页面会给出 **enrollment**（64 位 hex）；
3. 打开管理台 → 设备列表 → 找到该设备（引用号为 `op-…`）→ “重新登记/替换登记”；
4. 填入 enrollment，提交；
5. 设备端等待一次 poll，`registration` 变为 `approved`，`online` 变为 `true`；
6. 若 30 秒内仍是 `revoked`，确认管理台操作的是同一 `op-` 引用号，并检查
   服务端 `/api/v1/control/register` 是否返回 200/202。

> 注意：`replace_enrollment` 会清空该设备的旧 report 与旧任务，属于预期行为。
## 验收记录：CDN 链路成功（2026-12-11）

- 设备：0.3.168（`OTA_HOST=https://ota.oneprint.cloud`）；
- 目标：0.3.169，2,228,364 字节，sha256 `0eafed89…`；
- CDN：阿里云边缘安全加速 ESA，`ota.oneprint.cloud` → 源站 `oneprint.cloud`；
- 源站：新增 `ota.oneprint.cloud` 的 nginx server 块（沿用 `oneprint.cloud` 证书），
  `/ota/v1/` 反代到 oneprint-api。

时间线：

```
t=50s  uploading（下载中）
t=90s  0.3.169 / ota_0 / pending（已重启到新槽）
t=110s 0.3.169 / ota_0 / valid（健康确认通过）
```

结果：

```
task     = installed
device   = 0.3.169, result={id, state:installed}, otaValid=1
cloud    = online, link ok
```

对比：直连时下载 90–195s 且失败；CDN 后下载约 40s，一次通过。

## 关键前提

- ESA 回源带 `Host: ota.oneprint.cloud`，源站必须有对应 server_name，否则 404；
- 源站证书只需覆盖 `oneprint.cloud`，ESA 回源校验通过（实测）；
- 控制 API 经 ESA 仍正常（401/轮询），但需关注 WAF 规则。