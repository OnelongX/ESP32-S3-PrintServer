# USB/IP 下 Windows WIA/TWAIN 扫描限制

## 结论

在 **Brother MFC-7470D + usbip-win2（UDE 虚拟 USB）+ 厂商 WIA 驱动 `BrWi209d`**
组合下，Windows 经 USB/IP 的扫描 **不可用**。这不是 ESP32 固件或 USB/IP 转发
能修复的问题。

- USB/IP **打印**正常；
- 本地网页/手机扫描正常；
- Windows 直连 USB 的 WIA/TWAIN 正常；
- 只有“虚拟 USB/IP 设备 + 厂商 WIA 驱动”这一条路径失败。

## 现象

```
WIA.DeviceManager   → 能枚举 Brother MFC-7470D
item 属性           → 34 个（与直连一致）
Item.Transfer       → 失败，Unspecified error（0x80004005）
ESP32 /api/state    → scan=idle, usbip=attached, last=0（前后都不变）
```

`Transfer` 前后 ESP32 扫描状态完全不变，说明取图命令 **没有到达 USB/IP
线路**，失败发生在 PC 侧 `wiaservc → BrWi209d → usbscan`。

## 设备拓扑差异

虚拟路径（USB/IP）：

```
InstanceId     USB\VID_04F9&PID_0271&MI_01\3&2509AF98&2&0001
Parent         USB\VID_04F9&PID_0271\E69809K4J657251   ← usbip UDE 虚拟设备
LocationInfo   0000.0000.0000.001.000.000.000.000.000
BusNumber      0
Address        2
Service        usbscan
Status/Problem OK
```

直连路径：Parent 是真实 `USB\ROOT_HUB30` 下的设备，`LocationInfo`/`BusNumber`
对应物理端口。

`usbscan` 绑定、`BrWi209d` 加载都正常，但 `Transfer` 返回 `E_FAIL`，最可能是
厂商驱动对 USB 设备拓扑/端口做了校验，或依赖只有真实 USB 栈才有的行为。

## 为什么无法在本项目修复

- 设备端 USB/IP 已正确转发扫描仪接口与 `0x86` 中断、`0x81` 打印机中断；
- 本地扫描（ESP32 自己走 USB）正常，证明 USB 转发本身没问题；
- 失败点在 Windows 的厂商 WIA 驱动内部，固件侧看不到任何请求；
- ETW 没有 `usbscan`/`WIA` provider，Procmon 驱动在本机因签名校验无法加载，
  因此无法进一步拿到厂商驱动的内部 IOCTL 返回码。

## 客户建议

1. Windows 需要扫描时，优先使用 **本地网页/手机扫描**（已验证可用）；
2. 需要 WIA/TWAIN 时，把打印机/一体机 **直连 PC**，不要经 USB/IP；
3. USB/IP 只用于把打印机共享给 PC，不要承诺虚拟扫描；
4. `tools/fix-wia-registration.ps1` 只用于修复直连场景的 WIA/STI 注册，
   不能解决虚拟设备的 `Transfer` 失败。

## 复现与诊断记录

- 虚拟 WIA 枚举 34 属性、`Transfer` 失败：2026-12-10/11 实测；
- ESP32 `scan=idle`、`last=0` 前后不变：同上；
- USBPcap 无法捕获 UDE 虚拟设备（`-A` 不生成 pcap）；
- Procmon 驱动加载失败（数字签名无法验证）；
- `logman query providers` 无 `usbscan`/`Microsoft-Windows-WIA` provider。
