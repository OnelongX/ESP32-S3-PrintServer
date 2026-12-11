# USB/IP 与本地打印/扫描交接：真机验收步骤

目标：验证“USB/IP 占用 → 本地作业排队 → detach → 本地完成 → 再 attach”不会丢任务、
不重复打印、不死锁、不需要重启。

## 前置

- 设备 0.3.157+（云链路修复版）；
- 打印机接 ESP32 的 USB/OTG；
- PC 已装 usbip-win2，`usbip.exe` 可用；
- 本机与设备在同一局域网。

## 步骤

1. **基线**：`usbip port` 为空；设备 `/api/state` 显示 `usbip=ready`。
2. **attach**：`usbip.exe attach -r <device-ip> -b 1-1`，确认 PC 出现打印机。
3. **USB/IP 打印**：从 PC 打一页测试页，确认出纸。
4. **本地作业排队**：保持 attach，从设备网页发起一次本地打印（或扫描）；
   预期：任务进入 FIFO 等待，不报错、不重复。
5. **detach**：`usbip.exe detach -p <port>`；
   预期：本地任务不丢失、不重复；**实际可能直接完成**——USB/IP 代理把远端数据并入本地 9100 队列，按作业串行，而不是阻塞本地作业。验收标准是“不丢/不重复/不死锁”，不是“必须等待”。
6. **再 attach**：重新 `usbip attach`；
   预期：PC 再次出现设备，USB/IP 打印仍可用。
7. **并发**：attach 期间同时发起本地扫描 + 本地打印；
   预期：两者按 FIFO 串行，不互相踩踏。

## 判定

| 检查 | 失败条件 |
|---|---|
| 任务不丢 | 任一作业消失 |
| 不重复打印 | 同一作业出纸两次 |
| 不死锁 | 本地任务永久等待 |
| 无需重启 | 需要断电/复位才能恢复 |
| detach 后恢复 | 本地 USB 不可用 |
| 再 attach 可用 | 第二次挂载失败 |

## 记录

- 每一步的时间戳；
- `/api/state` 的 `printer.state`、`scan.state`、`usbip.state`；
- `usbip port` 的输出；
- 失败时的 `/api/settings/cloud` 与设备日志（若可获取）。

## 已知边界

- Canon MG2580S 不要做 attach（UDE 蓝屏风险）；
- 用 Brother 或其他已验证机型做交接测试。
## 本次真机记录（2026-12-11）

- 设备：0.3.159，Brother MFC-7470D，USB/IP 模式；
- PC：Windows 11，usbip-win2；

| 步骤 | 结果 |
|---|---|
| attach `1-1` | 成功，`usbip://192.168.3.151:3240/1-1` |
| Windows 枚举 | 复合设备 + `USB\VID_04F9&PID_0271&MI_01`（扫描） |
| attach 期间提交本地 RAW | 08:58:44 提交，4s 后 spooler `Printing`，8s 内完成 |
| **实际出纸** | **已确认** |
| detach | `usbip=ready`，printer connected |
| 再 attach / 再 detach | 两轮稳定，无需重启 |

结论：

- 本地作业在 USB/IP attach 期间**可以完成**（代理按作业串行，不阻塞）；
- 未观察到丢任务、重复打印、死锁或需要重启；
- 未覆盖：主机侧经 USB/IP 打印（测试 PC 没有绑定厂商 USB 打印驱动）、WIA/TWAIN、长时间稳定性。