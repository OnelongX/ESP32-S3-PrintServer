# USB/IP 导入端设计（ESP32 作为 USB/IP 客户端）

目标：在没有真打印机的情况下，让 ESP32 通过 USB/IP **导入**一台 PC 上的虚拟打印机，
使 `usb_printer.c`/打印驱动跑在“导入的 USB 设备”上，实现长期无硬件回归。

现状：

```
已有：USB/IP 导出（ESP32 是 stub，Windows 导入）
     PC 侧虚拟 HP 1020 服务器（tools/virtual-printer/usbip_hp1020.py，已验证）
新增：ESP32 作为 client 导入（本文档 + src/usbip_client.c 骨架）
```

## 架构

```
PC: usbip_hp1020.py（USB/IP server，导出 03f0:2b17 虚拟设备）
        ↑ TCP 3240（USB/IP wire 0x0111）
ESP32: usbip_client.c
        - 连接/DEVLIST/IMPORT，拿设备描述符与端点
        - URB_SUBMIT / 等待 URB_RET（control/bulk）
        ↓ 虚拟设备层（vusb）
usb_printer.c / 驱动（现有代码，接口不变）
```

关键点：**不改驱动**。在 `usb_printer` 之下加一层“虚拟 USB 设备”实现，与现有
esp-idf USB host 实现二选一（编译期 `PRINTSERVER_USBIP_IMPORT`）。

## 运行模型

- 一个 client 任务：`usbip_client_start(host, port)`；
- 连接后 DEVLIST（可选）→ IMPORT(busid `1-1`) → 用设备描述符填充 `usb_printer_info_t`；
- 端点：EP0 控制（claim 接口用）、bulk OUT（打印/固件）、bulk IN（状态）；
- URB 提交：`usbip_client_submit(ep, dir, data, len, timeout, &actual)`，内部
  - 编码 `usbip_header`（basic 20 + urb 28，网络序）；
  - 发数据（OUT）；读 48 字节应答（basic + ret_submit），读 IN 数据；
- 断线/错误：重建连接（服务器侧的“重枚举”= 连接断开 → 重新 IMPORT）。

## 与现有 USB 层的接口

`usb_printer.c` 需要的操作（现有实现基于 esp-idf usb_host）：

```
设备信息（vid/pid/mfg/mdl/cmd/身份）   ← 从设备描述符 + GET_DEVICE_ID 得到
claim 接口                            ← control SET_CONFIGURATION / claim
bulk OUT                              ← usbip_client_submit(OUT)
bulk IN                               ← usbip_client_submit(IN)
控制请求（GET_DEVICE_ID、复位）        ← usbip_client_submit(EP0, 控制)
```

建议：抽出 `usb_printer_backend_t`（info/claim/control/bulk），现有 host 实现与
USB/IP 导入实现各一份；`usb_printer.c` 只依赖 backend。

## 里程碑

1. **本文件 + `src/usbip_client.c` + `src/usbip_printer.c`**：连接、DEVLIST/IMPORT、URB submit、导入 printer 的 info/write/read（已编译通过，ON/OFF 两种构建）；
2. 虚拟设备层：把 backend 接口实现出来，`usb_printer.c` 切换到 backend；
3. 在 PC 上跑 `usbip_hp1020.py`，设备侧执行“枚举 + GET_DEVICE_ID + 打印”；
4. 与 gadget 方案（tools/virtual-printer/hp1020-ffs.c）二选一保留，或并存。

## 风险与限制

- USB/IP 的时序/错误语义与真实 USB 不完全一致（`ret_submit` 的状态码、短包、ZLP）；
- 服务器必须正确实现 bulk IN 与“重枚举”（连接断开）；
- 需要给固件加新的编译选项与内存（URB 缓冲、描述符缓存），注意 PSRAM 与任务栈；
- 不影响现有导出模式：导入端默认关闭，导出路径不动。

## 验收

```
设备日志：usbip_client: imported 03f0:2b17 (HP LaserJet 1020)
GET /api/state: printer.model = HP LaserJet 1020
pc 侧 usbip_hp1020.py: 收到 sihp payload、置 loaded、断开
打印一页：pc 侧捕获的 ZjStream 与 host 参考一致（bjl_decode.py）
```
