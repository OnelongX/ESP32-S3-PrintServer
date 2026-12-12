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

## 验证记录（2026-12-12，真机）

设备：ESP32-S3-N16R8，0.4.20 导入构建（`-UsbIp -UsbIpImport -UsbIpImportHost 192.168.3.125`）。
PC：`tools/virtual-printer/usbip_hp1020.py`（USB/IP 服务器，03f0:2b17）。

已验证：

- IMPORT 成功（串口 `usbip_client: imported 03f0:2b17`），描述符/1284/驱动匹配：
  `GET /api/state` → `printer.model = "HP LaserJet 1020 / ZjStream"`，connected。
- 服务器收到的 URB 序列（枚举）：
  `seq=1..4 ep=0x00 IN 18/9/32/384` → 设备描述符、配置（短/全）、GET_DEVICE_ID。
- 作业阶段：`seq=5 ep=0x01 OUT 119`（PJL）成功；`seq=6 ep=0x01 OUT 16` 失败：
  客户端 `urb ep=01 dir=out len=16 failed status=<garbage> got=<garbage> read=1`
  → 应答头被数据/错位字节替代（URB_RET 帧错位）。

未完成：导入后的整页打印（驱动在 16 字节 OUT 的回包读取处中止，`printer-write-error`，
`bytes_out=119`）。下一步：服务器/客户端两侧打印应答前后 48 字节 hex，确定帧长度错位。

相关修复（已提交）：
- `URB_RET` 头为 40 字节（basic 20 + ret_submit 20），不是 48；
- IN 请求不得写数据缓冲区（否则污染下一条 URB）；
- 服务器 bulk IN 队列：`@PJL JOB` → StartJob 应答、`@PJL EOJ` → EndJob 应答；
- 1284 GET_DEVICE_ID 加 2 字节大端长度前缀。

## CAPT 验证记录（2026-12-12）

- 服务器：`tools/virtual-printer/usbip_lbp3000.py`（04a9:266a，vendor 0xFF 接口，状态机移植自
  `src/qemu_capt_peer.h`，命令 `[cmd][total][payload]`、应答 6 字节分片）。
- 设备：`-UsbIp -UsbIpImport` 构建导入后，`/api/state` → `Canon LBP3000 / CAPT`。
- 打印：URF A4 600 dpi 一页 → `canon-capt-lbp3000` 驱动 → USB/IP → 服务器捕获 21696 字节
  CAPT 光栅；IPP status 0，任务 completed，1 页，7016/7016 行，`bytes_out=22614`。
- 崩溃修复：导入构建下 `usb_printer_get_status` 会 take 未初始化的 `s_p.lock`
  （`xQueueSemaphoreTake` assert）；已为导入路径加分支（无回传状态时返回 false）。
- 局限不变：CAPT ASIC 时序/应答字段来自合成模型，真机接口类/端点布局仍需抓包确认。
