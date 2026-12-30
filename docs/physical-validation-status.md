# OnePrint 实物验证状态

更新时间：2026-12-30

本文记录项目负责人确认的**实物验证范围**。它优先于根据上游项目兼容表、
host 测试、QEMU 或云遥测作出的推断。没有列在这里的驱动，不应当被描述为
“已实机验证”。

## 有实物验证记录的系列

- HP：LaserJet 1020、P1005、P1102、M125、M126、M153、M154
- **HP DeskJet 2722**（`hp-deskjet-2700`）已通过真机验收。项目负责人于 2026-12-28 确认本地打印和扫描，并于 2026-12-30 确认流式 `Transfer-Encoding: chunked` IPP-over-USB 彩色大图打印通过（`2478 × 3506`、300 dpi，输入约 12.93 MB、实际发送至打印机约 11.70 MB，`3506 / 3506` 行完整完成且设备恢复 `Ready`，突破原 4 MiB 缓存上限与 8 MiB PSRAM 物理容量）。设备可能上报为 `DeskJet 2700 series`，本次结论仅适用于 2722 的本地打印和扫描。0.5.12 新增的远程扫码打印已通过模拟测试，仍待真机出纸验证。
- **Canon G2810** 已确认 Lite 本地打印可用（`04a9:183a`、BJRaster3、`canon-g2810-bjr`）。USB 可能上报 [G2010 series](https://ij.manual.canon/ij/webmanual/Manual/All/G2010%20series/EN/CNT/Top.html)。该记录仅覆盖 G2810 的打印，扫描和 ESP32 固件支持需另行验证。
- Canon PIXMA：已有实物验证记录的若干型号（以既有记录为准）
- Canon LBP：LBP2900、LBP3000、LBP3010、LBP6000
- Samsung：ML-1915
- Dell：B1163
- Brother：MFC-7360、MFC-7470D

## 尚未上真机

- **`hp-laser-spl`**（HP Laser 103a/107a/108a、MFP 13x）：刚移植的
  驱动，几何沿用 `samsung-ml1915` 的 QPDL v3 路径，还没有真机记录。
  在当前 `main` checkout 中也还没有检到该驱动的源码，因此不能计入
  已支持或已实机验证清单。
- **`canon-g1010`**：experimental。基于 G1000 的离线协议参考，
  **没有 G1810 实物出纸验证**；不应当标为已验证。
- 其他只有 host、QEMU、合成抓包或云遥测的驱动：均不因此进入本清单。

## 对最近改动的约束

0.4.56 中 HP LaserJet 1020 系列的 300 dpi 输入与 1022n/nw PID 回退
只有软件测试、独立 JBIG 解码和 QEMU 验证；没有新增实物验证记录。
PrintBridge 的旧基线记录也不等同于 OnePrint 当前版本的实物验收。

## 与 ESP32-PrintBridge 的迁移交集

ESP32-PrintBridge 的驱动表只有 `HP1018 / HP1020 / HP1022` 三个条目；
其中 `compatibility/printers.json` 只有 HP LaserJet 1020 Plus 是
`baseline-tested`，HP1020、1018、1022 系列均为 `needs-device-test`。
因此将上述已实物验证系列与 PrintBridge 实际实现的驱动取交集，只有
**HP LaserJet 1020 系列（03f0:2b17）**。

这项交集已经迁移到 OnePrint：`hp-zjstream` 匹配、HP1020 启动固件
策略、300/600 dpi 输入（300 dpi 扩展到 600 dpi）以及 host 回归。
PrintBridge 没有 P1005/P1102/M125/M126/M153/M154、Canon PIXMA/LBP、
Samsung、Dell 或 Brother 的打印实现，无法从它迁移这些已验证机型；
它们属于 OnePrint 自身的驱动记录。HP1018 和 HP1022 系列仍应按未完成
实物验证的候选支持标注，不能因为出现在 PrintBridge 表中就升级为已验证。
