# HP 兼容性补齐记录

本轮把可以由型号身份和公开协议确定的路径接入主线，并保留了协议不明确时的安全行为。

## 已接入

- DeskJet 2130、2131、2132、2134、2135 及部分 Ink Advantage 213x 名称
  现在要求 HP、PCL3GUI/PCL3GUI2 两项条件同时满足，复用 DeskJet 1110/1210 的
  600 dpi RGB 主机渲染器。
- HP Laser 107w 和 HP Laser MFP 136w 在 USB PID、IEEE 1284 型号及
  `SPL`/`QPDL` 令牌都吻合时，选择 QPDL v3 JBIG1 档位。
- HP M15w、M126a 保留 IPP over USB / URF 路径。传输层支持
  标准 7/1/4 接口和已登记的 vendor bulk 接口。
- [HP DeskJet 2722 已通过真机验收](physical-validation-status.md)。该型号可能上报为
  DeskJet 2700 series，使用 `hp-deskjet-2700` 驱动，通过 USB IPP 发送 PWG Raster。
- 没有 IPP over USB 的 SPLC/SPL-C 彩色设备不会再误选黑白 QPDL。设备提供标准
  PDL 时使用对应 PCL/PS 档位，其他情况保持未匹配并等待专用协议档位。

## 仍需要实机验收

- DeskJet 2130/2135 的实际页边距、喷头模式和出纸
- Laser 107/MFP 136 的真实 QPDL/JBIG1 设备握手、状态查询和出纸
- P1005、P1006、P1505 的冷启动固件下发、重新枚举和出纸
- M15w、M126a 及 DeskJet 2700 系列其他型号的 IPP 能力和 URF/PWG 出纸
- 没有 IPP over USB 的 HP 彩色 SPLC 和老式 GDI 机型

主机夹具只能验证匹配、字节流结构和错误分支。它不能替代打印机真实引擎的
重新枚举、耗材状态响应和纸张输出验收。
