# Canon MG2580S 本地扫描与 PC 直连复测（0.3.154）

## 一、ESP32 本地扫描：失败（USB Host 层）

测试条件：0.3.154、Canon MG2580S 接 ESP32 的 USB/OTG 口，
`printer=Canon MG2500 series`、`connected=true`、`scanner=true`、`usbip=ready`。

`GET /scan/stream.jpg?paper=a4&dpi=150` 在 1.1 秒内断开：

```
/scan/status:
  state=failed
  error=timeout
  phase=StartJob
  usb_ep=7
  lines=0  bytes=607
  reconnect_usb=true
  scanner=false

/api/usb-diagnostics:
  scan_failed  a=-2  b=7  label=StartJob
```

结论：失败在扫描会话的 `StartJob` XML 命令，bulk OUT 端点 `0x07` 超时，
随后设备 `reconnect_usb=true`、扫描仪接口掉线。与 0.3.5/0.3.7 的历史记录一致。
这是 **ESP32 USB Host 层**的问题，不是缺墨导致。

## 二、PC 直连：扫描可用（缺墨状态下）

Canon 官方手册对 `1688` 的说明：`1688` 表示墨水耗尽；**只要空墨盒仍在位，
仍可扫描**（[Canon PIXMA MG2500 series, 1688](https://ij.manual.canon/ij/webmanual/ErrorCode/MG2500%20series/EN/ERR/1688.html)）。

实测（空墨盒在位）：

```
WIA devices = 1
device      = Canon MG2500 series
item_props  = 32
  6147/6148 = 300 / 300 dpi
  6151/6152 = 2480 / 3507（A4 @ 300dpi）
format      = {B96B3CAB-...}（BMP）
Transfer    = 成功，w=2480 h=3507 dpi=300，耗时 17.96 秒
```

打印：任务能进队列（`JobCount=1`），但因缺墨不会正常出纸；`PrinterStatus`
仍为 `Normal`。

## 三、修正

- **打印机没有坏**；`1688` 只是墨水耗尽，官方驱动如实上报；
- **缺墨只影响打印；扫描（空墨盒在位）仍可用**；
- 早先一次 `Transfer` 返回 `bytes=0` 是当时 WIA 读取方式导致，不是硬件故障；
- ESP32 本地扫描的 `StartJob` 超时是独立的 USB Host 问题，与缺墨无关。

## 四、建议

- 打印：换墨后再验证出纸；
- PC 扫描：可直接使用 WIA / Canon 驱动；
- ESP32 本地扫描：Canon MG2580S 仍需 USB 抓包/示波器级排查 `0x07` bulk OUT，
  对客户不要承诺该机型的本地扫描；
- 其他机型（Brother MFC-7470D）本地扫描已验证可用。

## 五、2026-12-11 复测：read_image 阶段 bulk IN 出错

再次在 ESP32 本地扫描（0.3.154，Canon MG2580S，空墨盒在位）：

```
/scan/status:
  state=failed
  error=I/O error
  phase=read_image
  usb_ep=136（0x88）
  lines=341
  bytes=14,943
  elapsed=7.0
  reconnect_usb=true
  scanner=false

/api/usb-diagnostics:
  scan_failed  a=-1  b=136  label=read_image
  reconnect    a=136
  transfer     a=136  b=1
```

- `a=-1` = `PIXMA_EIO`；
- `b=136` = 0x88，扫描仪 bulk IN 端点；
- `transfer b=1` = `USB_TRANSFER_STATUS_ERROR`。

结论：`StartJob`、`ModeShift`、参数下发、`StartScan` 都已成功，失败发生在
`0x88` bulk IN 读图传输本身，属于 **USB Host 层错误**，不是扫描仪命令/协议错误。
Canon MG2580S 本地扫描仍不可靠；PC 直连扫描可用。