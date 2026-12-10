# Canon MG2580S 本地扫描复测（0.3.154）

## 测试条件

- 固件：**0.3.154**（串口刷 app 到 `0x20000`，保留 NVS）；
- 设备：ESP32-S3-N16S8，USB/OTG 接 Canon MG2580S；
- 识别：`printer=Canon MG2500 series`、`connected=true`、`scanner=true`、`usbip=ready`；
- 驱动：`canon-mg2500`（USB `04a9:176d`）。

## 结果：失败

`GET /scan/stream.jpg?paper=a4&dpi=150` 在 1.1 秒内断开，设备端状态：

```
/scan/status:
  state=failed
  error=timeout
  phase=StartJob
  usb_ep=7
  lines=0
  bytes=607          ← 只有 JPEG 头
  reconnect_usb=true
  scanner=false

/api/usb-diagnostics:
  scan_failed  a=-2  b=7  label=StartJob
  reconnect    a=7
  timeout      a=7
```

## 判定

- 失败发生在扫描会话的 **`StartJob`** XML 命令，bulk OUT 端点 **`0x07`**；
- 1 秒内超时，随后 `reconnect_usb=true`，扫描仪接口从 USB 消失（`scanner=false`）；
- 未进入 `ModeShift`、校准或图像读取阶段；
- 与之前记录一致：
  - 0.3.5：`StartJob` bulk OUT `0x07`，USB transfer status 1；
  - 0.3.7：同一端点软件超时，transfer 仍 pending。

## 结论

**Canon MG2580S 在这块 ESP32-S3 的 USB Host 上本地扫描仍不可用**，属于
`StartJob` 写失败/超时的已知硬件/USB 栈问题，不是 0.3.154 的回归。直连 PC
扫描是该机型唯一已验证可用的路径。本地打印本轮未复测。

## 后续

- 若继续攻该机型，需要 USB 抓包或示波器级排查 `0x07` bulk OUT 的握手；
- 对客户不要承诺 Canon MG2580S 的本地扫描；
- 其他机型（Brother MFC-7470D）本地扫描已验证可用。

## 2026-12-11 补充：缺墨，PC 端验收未完成

PC 直连复测时 Canon 报 `1688`（墨水耗尽），因此：

- 打印任务能进队列（`JobCount=1`），但打印机不会实际出纸；
- `WIA Item.Transfer` 返回空图像（`bytes=0`、无 `FormatID`、无宽高），不能视为扫描成功；
- **Canon MG2580S 的 PC 端打印/扫描验收本次未完成**，需换墨、清除 `1688` 后重测；
- ESP32 本地扫描的 `StartJob` 超时是独立的 USB Host 问题，与缺墨无关。