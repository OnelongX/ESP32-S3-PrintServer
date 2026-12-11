# 恢复模式（开发版）

面向“应用层把设备配坏了、但又够不到串口”的场景：Wi-Fi 配错、云配置损坏、USB/IP 卡住、驱动档案异常、崩溃循环。

## 触发（三选一）`n`n1. **本地网页**：`POST /api/settings/recovery`，body 为 `<csrf>` + 换行 + `recovery`（CSRF 从 `/api/settings/network` 的 `token` 取），仅局域网；`n2. 上电时按住 **GPIO4**（第二个按钮）≥2.5 秒；`n3. 连续 3 次快速重启（崩溃循环）。`n`n> **BOOT（GPIO0）不能在上电时按住**：那会进入 ROM 串口下载模式，固件不会运行。`n`n## 原触发说明

1. **上电时按住 BOOT（GPIO0，或 GPIO4 第二个按钮）≥2.5 秒**；
2. **连续 3 次快速重启**（崩溃循环）：启动计数在 NVS `recovery/boots`，健康运行 60 秒后清零；
3. 空闲长按 6 秒进入配网热点（原有行为不变）。

## 恢复动作

- 清除 Wi-Fi 凭据（`net_setup/wifi_v1`）；
- 清除 USB/IP 开关（`usbip/enabled`）；
- 清除云端配置（`cloud_v1` 全部，含登记与目录缓存）；
- 置位 `net_setup/setup_once`；
- 重启进入**配网热点**，重新配网后再自动注册/上报。

不触碰 OTA 签名锚点、分区表和 bootloader。

## 实测（2026-12-11，0.3.173）`n`n```n触发：POST /api/settings/recovery → 200 {"ok":true}`n结果：设备 12 秒内从局域网消失，进入配网热点；`n      云端最后一次上报停在触发前，之后离线。`n`n## 边界

- 恢复模式**不能**修复 bootloader/分区表损坏——那需要串口/USB 刷写；
- 恢复后设备会生成新的凭据，云端出现一个**新的待确认设备**；旧的 `op-…` 记录仍留在列表里（可撤销），需要批准新记录；
- 触发是本地物理动作，没有网络入口，不存在远程触发。

## 未做

- QEMU 回归用例（崩溃计数/按钮触发需要模拟 NVS 与 GPIO，尚未加入）；
- 恢复页面（当前复用配网热点，仅清配网；云端/驱动清理由恢复流程自动完成）。

## 代码

- `src/recovery.c` / `src/recovery.h`；
- `main.c`：`app_main` 开头调用 `recovery_boot()`，60 秒后 `recovery_healthy()` 清计数。