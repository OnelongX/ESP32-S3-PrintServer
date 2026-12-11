# Windows 黑盒验收记录：Brother MFC-7470D over USB/IP（2026-12-11）

本机 Windows 通过 `usbip.exe` 挂载 192.168.3.151 的导出设备（`1-1`，04f9:0271，
Full Speed），运行 `tools/collect-windows-acceptance.ps1` 采集。采集后已 detach。
原始 JSON：

- `docs/acceptance/windows-2026-12-11-before.json`（未挂载）
- `docs/acceptance/windows-2026-12-11-attached.json`（挂载中）

## 未挂载

```
usbip 设备：0
PnP：0
WIA：0
本机打印机：3 台（与本设备无关）
```

## 挂载后

`usbip port`：

```
Port 01: device in use at Full Speed(12Mbps)
  Brother Industries, Ltd : unknown product (04f9:0271)
  -> usbip://192.168.3.151:3240/1-1
```

PnP（全部 `OK`，Problem 0）：

```
USB\VID_04F9&PID_0271&MI_00          Brother MFC-7470D
USB\VID_04F9&PID_0271\E69809K4J657251  USB Composite Device
USBPRINT\BROTHERMFC-7470D\...         Brother MFC-7470D Printer
```

打印机队列：

```
Brother MFC-7470D Printer   Brother MFC-7470D Printer  USB001
Canon MG2500 series Printer Canon MG2500 series Printer USB002
OnePrint RAW                Brother Laser Type1 Class Driver OnePrint_RAW2
```

WIA：

```
{6BDD1FC6-810F-11D0-BEC7-08002BE2092F}\0000  Brother MFC-7470D
wiaTransfer = { ok: false, error: "Unspecified error" }
```

Bugcheck：3 条历史记录，挂载/断开后无新增。

## 实际打印（`-Print`）

```
打印机：Brother MFC-7470D Printer（USB001，厂商驱动）
提交：  "OnePrint acceptance 2026-12-11T22:39:…" | Out-Printer
结果：  submitted=true，5 秒后队列为空（作业完成）
USB/IP：设备侧 proxyBytes=10543（打印流经 USB/IP 转发到物理打印机）
设备：  打印后 idle，0 活动作业
```

这是 Windows 厂商驱动 → USB/IP → ESP32 代理 → 物理打印机的完整链路；纸张/墨量需人工目视确认。

## 结论

- Windows 能正确枚举 USB/IP 虚拟设备，**USBPRINT 类驱动与 Brother 厂商驱动均绑定成功**，队列存在
  （USB001）；
- **实际打印走通**：作业提交后完成，USB/IP 代理转发了 10.5 KB 打印流；
- WIA **枚举成功**，但 `Transfer` 失败（`Unspecified error`）——与此前记录的厂商 minidriver
  拒绝虚拟设备一致；
- 本次挂载/断开未产生新的蓝屏记录。

## 未覆盖

- 实际出纸（需要授权打印测试页）；
- 长时间打印/扫描稳定性；
- Canon MG2500 经 USB/IP 的驱动行为。
