# OnePrint 0.3.153 刷机教程（官方工具）

本文用 Espressif 官方工具刷入 OnePrint 固件。三种方式任选一种：

1. **Espressif Flash Download Tool**（Windows 图形界面，最直观）
2. **esptool**（官方命令行，跨平台）
3. **ESP-IDF `idf.py`**（已有 ESP-IDF 工程时）

OTA 升级不需要 USB 线，见第 6 节。

---

## 1. 准备

### 板子与接线

- 板子：**ESP32-S3-N16S8**（16 MB Flash / 8 MB PSRAM）
- 板子通常有两个 USB-C：
  - **UART**（CH343 串口）→ 接 PC，用于刷机、日志、供电；
  - **USB/OTG** → 接打印机（刷机时不需要接）。
- 刷机只接 **UART** 口。请使用能传数据的 USB 线。

### 安装串口驱动

设备管理器里应出现：

```
端口 (COM 和 LPT)
  USB-Enhanced-SERIAL CH343 (COM6)
```

- 没有出现：安装 CH343/CH34x 驱动（WCH 官方），换 USB 线/接口。
- 记下 COM 号（本文以 **COM6** 为例）。

### 进入下载模式

ESP32-S3 通常能自动复位进入下载模式。如果提示 `Failed to connect`：

1. 按住板上的 **BOOT** 键；
2. 点一下 **RST/EN**（或重新插拔 USB）；
3. 松开 BOOT；
4. 再执行刷机命令。

### 刷机文件

| 文件 | 大小 | 地址 | 用途 |
|---|---|---|---|
| `firmware/OnePrint-0.3.153-full.bin` | 16 MB | `0x0` | 首次安装/救砖/恢复，**会清 NVS** |
| `firmware/OnePrint-0.3.153.app.bin` | ~2.2 MB | `0x20000` | 串口只更新 app，保留 NVS |
| `ota/OnePrint-0.3.153.espota` | ~2.2 MB | OTA | 网页/命令行 OTA，保留 NVS |

> **NVS** 里是 Wi-Fi、管理密码、云端 token、USB/IP ACL 等配置。full 会覆盖成 0xFF，刷完要重新配网。

---

## 2. 方式 A：Espressif Flash Download Tool（Windows）

### 下载

从 Espressif 官网下载 **Flash Download Tool**：

- 搜索 “Espressif Flash Download Tool” 或访问 Espressif 官网的 Support → Download → Flash Download Tools；
- 解压后运行 `flash_download_tool_*.exe`。

### 配置

1. 芯片选择 **ESP32-S3**，工作模式 **Develop**，点击 **OK**；
2. 进入 **SPIDownload** 页面；
3. 勾选第一行，选择文件并填地址：

| 行 | 文件 | 地址 |
|---|---|---|
| 1 | `OnePrint-0.3.153-full.bin` | `0x0` |

  或只更新 app：

| 行 | 文件 | 地址 |
|---|---|---|
| 1 | `OnePrint-0.3.153.app.bin` | `0x20000` |

  也可以分别烧录四个文件（与 full 等价）：

| 文件 | 地址 |
|---|---|
| `bootloader/bootloader.bin` | `0x0` |
| `partition_table/partition-table.bin` | `0x8000` |
| `ota_data_initial.bin` | `0xf000` |
| `usb_host_probe.bin` | `0x20000` |

4. 右侧设置：

```
SPI SPEED: 80MHz
SPI MODE:  DIO
FLASH SIZE: 16MB
COM:       COM6
BAUD:      460800（不稳定时改 115200）
```

5. 点击 **START**；
6. 若提示连接失败，按第 1 节的 BOOT 方法重试；
7. 看到 `FINISH` 后，按 RST 重启。

---

## 3. 方式 B：esptool（官方命令行）

### 安装

```bash
pip install esptool
python -m esptool version
```

> 新版是 `esptool`（命令 `write-flash`），旧版是 `esptool.py`（命令 `write_flash`），参数相同。下面用新版写法。

### 烧 full（首次/恢复，会清 NVS）

```bash
python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash \
  --flash-mode dio --flash-freq 80m --flash-size 16MB \
  0x0 OnePrint-0.3.153-full.bin
```

### 只烧 app（保留 NVS）

```bash
python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash \
  --flash-mode dio --flash-freq 80m --flash-size 16MB \
  0x20000 OnePrint-0.3.153.app.bin
```

### 分别烧四个文件

```bash
python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash \
  --flash-mode dio --flash-freq 80m --flash-size 16MB \
  0x0     bootloader/bootloader.bin \
  0x8000  partition_table/partition-table.bin \
  0xf000  ota_data_initial.bin \
  0x20000 usb_host_probe.bin
```

### 常见参数

- `-b 115200`：波特率不稳定时改用 115200；
- `--before default-reset --after hard-reset`：默认行为，一般无需显式写；
- `erase-flash`：整片擦除（会清 NVS 和 OTA 记录）：

```bash
python -m esptool --chip esp32s3 -p COM6 erase-flash
```

---

## 4. 方式 C：ESP-IDF `idf.py`

已有 ESP-IDF 工程时：

```bash
idf.py -p COM6 -b 460800 flash
idf.py -p COM6 monitor
```

- `idf.py flash` 只烧 app（以及构建产物里的 bootloader/分区表，若需要），保留 NVS；
- 需要整片恢复时仍用第 3 节的 `esptool` + full；
- `idf.py -p COM6 erase-flash` 整片擦除。

---

## 5. 第一次启动

1. 刷完后按 RST（或重新插拔 USB）；
2. 串口应看到启动日志，最后出现 IP 地址；
3. 首次开机会进入 **Wi-Fi 配网热点**（`OnePrint-...`），用手机/电脑连接并按提示配置；
4. 配网完成后访问设备 IP（如 `http://192.168.3.151`）。

验证：

```
http://<设备IP>/api/state
```

应看到 `printer`、`scan.scanner=true`、`usbip` 状态，以及固件版本 `0.3.153`。

---

## 6. OTA 升级（不需要 USB 线）

OTA 使用签名包 `ota/OnePrint-0.3.153.espota`，保留 NVS/配置。

### 网页升级

1. 浏览器打开设备页面；
2. 进入 **固件更新/OTA**；
3. 选择 `OnePrint-0.3.153.espota` 上传；
4. 设备校验签名和版本（必须比当前版本新），写入备用 OTA 分区；
5. 重启后确认；确认失败会自动回滚。

### 命令行升级

```bash
python tools/signed_ota.py <设备IP> ota/OnePrint-0.3.153.espota
```

- 设备启用了 LAN token 时追加 `--token <token>`；
- 脚本只 POST 一次，不会自动重试；
- 升级后设备会切换 OTA 分区并重启，确认成功后版本变为 `0.3.153`。

> OTA 要求包版本**严格大于**当前版本。当前 `0.3.152` 可直接升 `0.3.153`；同版本不能重复安装。

---

## 7. 故障排查

### 找不到 COM 口

- 确认用的是板子的 **UART** USB-C，不是 USB/OTG；
- 安装 CH343 驱动，换数据线；
- 设备管理器看是否有 `USB-Enhanced-SERIAL CH343`。

### `Failed to connect` / 同步失败

- 按第 1 节进入下载模式（BOOT + RST）；
- 降低波特率：`-b 115200`；
- 确认 COM 号正确，串口没有被其他程序占用（关闭串口助手/监视器）。

### 刷完启动不了 / 反复重启

- 用 **full** 整片重刷；
- 必要时先 `erase-flash` 再刷 full；
- 注意 full 会清 NVS，刷完要重新配网。

### OTA 失败

- 版本必须更新（`0.3.153` > 当前版本）；
- `.espota` 必须由对应私钥签名，设备公钥不匹配会被拒绝；
- 设备需联网且 OTA 授权已通过；
- 看 `/update/status` 的返回码与原因。

### 刷机后 USB/IP 或扫描异常

- 确认用的是本发布包的固件；
- 本地网页扫描应可用；Windows 厂商 WIA/TWAIN 经 USB/IP 仍未验证（见 README 的已知限制）；
- USB/IP 是明文，只在可信 LAN 使用或启用 ACL。

---

## 8. 地址速查

| 区域 | 地址 |
|---|---|
| bootloader | `0x0` |
| 分区表 | `0x8000` |
| NVS | `0x9000`（full 会覆盖，app/OTA 保留） |
| otadata | `0xf000` |
| app（ota_0） | `0x20000` |

Flash 参数固定为：

```
--flash-mode dio --flash-freq 80m --flash-size 16MB
```

---

## 9. 一句话总结

- **第一次/救砖**：刷 `full` 到 `0x0`（会清配置，刷完重新配网）；
- **串口升级**：刷 `app` 到 `0x20000`（保留配置）；
- **日常升级**：用 `espota` 走网页或 `signed_ota.py`（保留配置）。
