# OnePrint 实物验证状态

更新时间：2026-12-22

本文记录项目负责人确认的**实物验证范围**。它优先于根据上游项目兼容表、
host 测试、QEMU 或云遥测作出的推断。没有列在这里的驱动，不应当被描述为
“已实机验证”。

## 有实物验证记录的系列

- HP：LaserJet 1020、P1005、P1102、M125、M126、M153、M154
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
