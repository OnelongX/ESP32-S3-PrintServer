<div align="center">

<img src="docs/banner.svg" alt="OnePrint · ESP32-S3 局域网打印与扫描桥" width="100%" />

# OnePrint

**让受支持的 USB 打印机接入 Wi-Fi：用一块 ESP32-S3 实现 AirPrint、RAW 9100 和网页扫描。**

[![目标硬件](https://img.shields.io/badge/Target-ESP32--S3--N16R8-E7352C?style=for-the-badge&logo=espressif&logoColor=white)](sdkconfig.defaults)
[![开发状态](https://img.shields.io/badge/Status-Development%20candidate-F59E0B?style=for-the-badge)](#当前状态与已知问题)
[![CI 状态](https://img.shields.io/github/actions/workflow/status/OnelongX/ESP32-S3-PrintServer/ci.yml?branch=main&style=for-the-badge&label=CI)](https://github.com/OnelongX/ESP32-S3-PrintServer/actions/workflows/ci.yml)
[![License](https://img.shields.io/badge/License-MIT-22C55E?style=for-the-badge)](LICENSE)

[English](README.md) · **简体中文** · [官网](https://oneprint.cloud/)

[快速开始](#快速开始) · [兼容范围](#打印机兼容范围) · [硬件与按键](#硬件与按键) · [故障排查](#故障排查) · [OTA 升级](#网页固件更新ota) · [开发与测试](#开发与测试)

</div>

### 联系 OnePrint

如果遇到打印机适配、固件升级或扫描问题，可以扫描二维码联系我们。也可以访问 [OnePrint 项目主页](https://oneprint.cloud/) 查看最新项目动态。

<p align="center">
  <img src="site/assets/wechat-qrcode.png" alt="OnePrint 联系二维码" width="260" />
</p>

### 支持开源项目

如果 OnePrint 对你有帮助，欢迎通过微信支付或支付宝支持项目维护。

<p align="center">
  <img src="site/assets/wechat-pay-qrcode.png" alt="微信支付二维码" width="220" />
  <img src="site/assets/alipay-qrcode.png" alt="支付宝二维码" width="220" />
</p>

> [!WARNING]
> **当前是开发候选，不是已完成客户验收的发布版。** 源码版本以 [CMakeLists.txt](CMakeLists.txt) 为准，不代表已有同版本正式发布包，也不代表板子已升级。完整 native/QEMU 集成仍有[已知失败](#当前状态与已知问题)；目录匹配、单元测试和仿真不能代替实机出纸验收。仅限可信局域网使用。

OnePrint 优先由 **ESP32-S3 在本地转换**打印协议；匹配内置驱动时不依赖电脑、NAS、CUPS 或互联网。网页上传的文档由当前浏览器渲染。除 USB 打印机外，也可转发到匹配的局域网 TCP 9100 打印机；扫描仅限已实现的扫描后端。

项目基于 [ngxson/esp32-usb-to-airprint](https://github.com/ngxson/esp32-usb-to-airprint)，上游基准见 [UPSTREAM_REVISION](UPSTREAM_REVISION)。

## 主要功能

| 功能 | 能做什么 | 使用边界 |
| :--- | :--- | :--- |
| **AirPrint / IPP** | 从苹果设备及兼容的 Android/Mopria 等系统打印服务发起打印 | 需要匹配的内置编码器和兼容目标，不是所有 USB 打印机都能用 |
| **RAW TCP 9100** | 将电脑或 App 驱动生成的数据直通 USB | 要求 USB 打印机类 `7/1/1` 或 `7/1/2`。已识别的双向 CAPT 设备可回传部分控制应答，详见[离线验证](docs/lbp3000-offline-print.md) |
| **中文网页工作台** | PDF/图片打印、预览、旋转裁切、证件拼版、本地文件库 | Svelte + PDF.js；本地文件属于当前浏览器，不在其他设备间自动同步 |
| **扫描与 PDF** | 网页 JPEG 扫描、灰度、纸底提白、多页合并 PDF | 指定 Canon/Brother 平板或网络 HTTP eSCL；不支持 ADF，Brother USB 仅网页扫描 |
| **独立打印/扫描目标** | 分别选择 USB / 网络 TCP 9100 打印及 USB / HTTP eSCL 扫描 | 同一 USB 设备共享作业锁，独立后端可并行 |
| **诊断与升级** | 只读 USB 事件页、签名 `.espota` 升级、物理授权裸 `.bin` 维护 | 可选 LAN 口令不等于覆盖所有接口的管理员鉴权 |

## 快速开始

### 1. 准备与接线

准备 **ESP32-S3-N16R8**（16 MB Flash、8 MB Octal PSRAM）、合适的电源、OTG 数据线和有匹配驱动的打印机。选购前先看[兼容范围](#打印机兼容范围)。

- 电脑接开发板 **COM/UART** 口，用于首次烧录。
- 打印机接开发板 **原生 USB/OTG** 口，不是串口转换口。
- 按板卡原理图提供 USB **5 V VBUS**，不要盲目短接焊盘。
- 尚未安装适用固件时，先看[构建与烧录](#构建与烧录)。**不要将 QEMU 镜像刷入实机。**

<a id="手机热点配网"></a>

### 2. 手机热点配网

1. 连接 **`OnePrint-Setup-XXXXXX`**。首次热点默认开放，已设置热点密码的设备使用原密码。手机提示“无互联网”时选择保持连接。
2. 打开 **`http://192.168.4.1/`**。只有热点时，首页自动跳转到配网页。若要离线使用，点击页面底部的「进入工作台」。如需修改热点密码，可在提交 Wi-Fi 前打开 `http://192.168.4.1:8080/manage`。
3. 选择 **2.4 GHz** Wi-Fi 并提交密码。正在连接时重新打开首页会显示进度。设备验证连接并取得 IPv4 后才保存，失败不覆盖原有可用配置。
4. 配网成功后，首页恢复为工作台。手机或电脑连到同一局域网后，打开配网页显示的 IP，也可在支持 `.local` 解析时打开 **`http://oneprint.local/`**。

升级保留已有发现名称和主机名；旧设备不一定叫 `oneprint.local`，请使用原地址。空闲时长按 **BOOT 至少 6 秒后松开**可重开配网（OLED 休眠时先短按唤醒）。热点内可恢复 DHCP，无需重输已保存的 Wi-Fi 密码；连接原 Wi-Fi 失败约 30 秒也会自动进入热点。

### 3. 开始打印或扫描

| 使用方式 | 操作 |
| :--- | :--- |
| **iPhone / iPad / Mac** | 系统“打印”中选择 OnePrint 或已保存的名称；使用工作台配置的 **AirPrint 默认目标** |
| **网页打印** | 打开 **文件打印**（`/#/printer`），上传 PDF/图片、选择目标并提交；查看作业最终状态 |
| **Windows 原厂驱动** | 添加标准 TCP/IP 端口，填写打印桥 IP，选择 **RAW / 9100**，关闭 SNMP 状态查询，使用对应型号驱动 |
| **网页扫描** | 打开 **网页扫描**（`/#/scanner`），首次建议“玻璃板、A4、150 dpi”；受支持 Canon 可用 AirScan/eSCL，Brother USB 不发布 AirScan |

**手机 App 通过 9100 能打印，不等于内置 AirPrint 驱动已支持该机型。** App 可能自带编码器；HTTP/IPP 请求成功也不代表已经出纸。

**HP LaserJet 1020：网页能打、Windows 9100 出白纸。** 工作台识别到 USB 型号 `03f0:2b17` 后，会在「打印机管理」页显示 Windows 驱动和端口设置。先在 Windows「打印机属性 → 高级 → 驱动程序」核对是否为 HP LaserJet 1020 专用驱动；不要选通用 PCL / PS 驱动。使用现有 RAW 9100 端口打一张 Windows 测试页。若用的是正确驱动仍出白纸，核对端口与设备日志；重新上传冷启动 `.dl` 固件不会改变 Windows 的打印数据。

**可选的 CUPS 兜底：** USB 打印机本地未匹配时，已完成云登记的设备会在工作台自动提供经过验证的转换方案，无需手选驱动。经用户确认，仅将本次所选页面交给服务器临时转换。实机出纸通过后，运维可发布签名规则，让符合条件的设备自动更新本地匹配。服务端代码和部署文档在独立的私有工作区维护。AirPrint、RAW 9100 和扫描不走这个转换通道。

## 打印机兼容范围

**目前不能宣称“已支持 6000 种打印机”。** [2026-12-05 目录审计](docs/printer-compatibility.md)检查了 **6,023 条记录**，其中 **3,308 条匹配已有编码器**。这是身份匹配统计，不是实机支持数，更不是固件内置了 6,023 个可用驱动。

| 机型 / 协议族 | 已实现路径 | 证据与限制 |
| :--- | :--- | :--- |
| **Canon MG2550S** | BJL 打印；平板网页扫描 / eSCL | 上游报告实机验证，不代表所有 MG2500 别名都已验收 |
| **Canon MG2580S / MG2500 别名** | MG2500 配置；平板扫描后端 | MG2580S 在 ESP32 上扫描 `StartJob` 初始化失败；匹配型号不等于测通 |
| **其他 Canon PIXMA** | 部分 BJL 配置与平板后端 | 主要为上游或配置覆盖，未另行记录的型号不承诺实机支持，系列见下方 |
| **Canon G1010 / G1810** | 实验性 `canon-g1010`，300/600 dpi | 参考数据流测试；G1810 实机出纸未验证（[说明](docs/canon-g1010-experimental.md)） |
| **Brother MFC-7360 / 7360N** | HBP 黑白单面；平板网页扫描 | 7360 有下文限定的历史实机记录；7360N 及完整分辨率/客户端矩阵待验收（[打印](docs/brother-mfc7360.md)、[扫描](docs/brother-web-scan.md)） |
| **Brother MFC-7470D** | BR-Script3 / PostScript 黑白单面；平板网页扫描 | 已完成实机打印与扫描验证 |
| **Brother HBP 系列** | 与 Brother 官方 `rawtobr3` 对齐的两套版式：2010（`brother-mfc7360`、`brother-hl2240`、`generic-brlaser`）与 2014（`brother-mfc7380`、`brother-hbp2260`）；600 dpi、A4/Letter，带双面器的机型支持双面；Owl-Maintain 表中其余机型回落到 `generic-brlaser` | 作业头尾、分带框架与逐行解码均已在主机验证；逐机型实机出纸未验证（[说明](docs/brother-brlaser.md)） |
| **Brother HL-720/730** | Ghostscript `gdevhl7x` 风格 HBP/GDI 流；300/600 dpi、A4/Letter 单面 | 合成流已解码回像素；实机出纸未验证（[说明](docs/brother-brlaser.md)） |
| **较老的 Brother PCL 机型** | command-set 匹配失败时，Gutenprint model=2/3/6 表项分别回退到通用 PCL2/PCL3/PCL6 | 回退 profile 仍属试验性；HL-720/730 使用独立的试验性 `brother-hl7x0` profile（[说明](docs/brother-brlaser.md)） |
| **Brother 彩色 PCL 激光机** | Gutenprint 5.3.6 彩色机型 HL-2400CeN、HL-2600CN、HL-3400CN、HL-3450CN、HL-4040CN，走 `generic-pcl-color` | RGB 彩色路径；仅完成合成 300/600 dpi 验证（[说明](docs/brother-brlaser.md)） |
| **Canon CAPT LBP 系列** | 独立双向 USB CAPT v2/v3 驱动，300 与 600 dpi，必须有回读通道 | 合成协议与回归测试覆盖（基线已在参考侧 v2/v3 移植后重钉），逐款实机验收待完成（[记录](docs/capt-validation.md)） |
| **HP 主机驱动型激光打印机** | ZjStream / ZjStream Pro / XQX 编码器 | 逐型号实验性支持；冷启动文件仅准入 1018/1020（[说明](#hp-冷启动固件)） |
| **标准协议 / 热敏标签机** | PCL5e、PCL-XL、PostScript L2、PCLm、IPP/PWG、Brother HBP、ESC/P-R、SPL2、ESC/POS、TSPL、ZPL II | 协议或型号匹配不是逐款实机验证（[审计](docs/printer-compatibility.md)） |
| **Samsung / Xerox / Dell QPDL v3** | 600 dpi 黑白 QPDL v3：19 款 Samsung、Xerox Phaser 3140/3155、Dell B1160/B1163/B1165 | 仅匹配器与样张覆盖；实机出纸和逐型号边距未验证（[说明](docs/qpdl-v3-family.md)） |
| **SPLC / SPL-C 彩色激光** | 没有原生彩色 SPLC 编码器；设备存在 IPP-over-USB 7/1/4 时可走 URF/PWG | 不宣称彩色驱动支持；没有 IPP-over-USB 的设备仍为未匹配（[说明](docs/splc-color.md)） |
| **oneprint/lite 迁移：Canon UFR II LT / UFR II** | `canon-lbp6030`（LBP6030/6040/6018L/6230）、`canon-ufrii-jbig`（MF3010，含扫描）、`canon-ufrii-jbig600`（LBP151/161/252/MF4360，双面）；300/600 dpi 黑白 | 自研 CPCA v2 + JBIG1 分带；仅主机编译与驱动表不变量检查，无实机出纸 |
| **oneprint/lite 迁移：Canon CARPS 与 CAPT v1** | `canon-carps`（MF3110/MF5700/imageCLASS D300）、`canon-capt-v1`（LBP-810/1120/1210/3200） | CAPT v1 独立成文件；四个 CAPT v2/v3 变体已在参考侧 v2/v3 移植后重钉基线；无实机出纸 |
| **oneprint/lite 迁移：Epson ESC/P2 喷墨** | `epson-escp2`，360/720 dpi 彩色，恒定 O(row) 内存 | 面向没有 ESC/P-R 的老 L 系列；无实机出纸 |
| **oneprint/lite 迁移：JBIG 主机驱动型激光（foo2zjs 血统）** | `ricoh-ddst`、`xerox-hbpl2`、`xerox-hbpl2-color`、`hp-clj2600`、`km-lavaflow`、`km-opl`、`hp-cp1025-color`；600 dpi | 分帧与边距沿用 CUPS foo2zjs 驱动；整页平面缓冲（见内存说明）；无实机出纸 |
| **oneprint/lite 迁移：Kyocera KPSL / Pantum PL / OKI HIPERC** | `kyocera-kpsl`（双面）、`pantum-pl`、`oki-hiperc`（彩色，双面） | `oki-hiperc` 仍宣告 300/600 dpi 彩色；彩色页所需 CMY 平面放不进当前空闲 PSRAM 时，会在产生任何页面数据之前拒绝该作业（`color-out-of-memory`），黑白不受影响；无实机出纸 |
| **oneprint/lite 迁移：更多 Samsung QPDL 家族** | `samsung-qpdl1`、`samsung-qpdl3`、`samsung-m2020`、`samsung-scx4000`、`samsung-qpdl5` | 与既有 QPDL v3 驱动并存，既有驱动字节未改；无实机出纸 |
| **IPP over USB** | `generic-ipp-usb` 使用 7/1/4 接口。Epson 和 HP 的 URF 档位使用打印机类端点 | 没有 7/1/4 时，`hp-m15w` 和 `hp-deskjet-2700` 可使用匹配的厂商接口。512 KiB 以内的请求先在 PSRAM 缓存并转成 `Content-Length` 发送；更大的彩色/多页 `Transfer-Encoding: chunked` 作业会自动切换为流式直出，不再受 4 MiB 上限限制。这类驱动不用于 RAW 9100 队列 |
| **HP DeskJet 2700 / 2722** | `hp-deskjet-2700` 支持 A4 和 Letter，150 / 300 dpi 彩色 PWG Raster | 2722 可能上报为 2700 series。对 `03f0:1853`，厂商打印接口为 `ff/cc/00`，独立的 `ff/04/01` 用于 USB eSCL 平板扫描。需在 HP 管理页启用 WebScan。工作台支持 300 / 600 dpi 彩色或灰度 JPEG，600 dpi 需保持网页打开。[HP DeskJet 2722 本地打印和扫描已通过真机验收](docs/physical-validation-status.md)。0.5.12 远程扫码打印支持 A4 黑白 300 dpi，每次最多 3 页，仍待真机出纸验证。其他 2700 系列型号需分别验证。 |
| **参考协议档位（仅手动选择）** | `samsung-m2070-ref`、`samsung-ml2160-ref`、`samsung-scx3400-ref`、`brother-dcp7080-jbig1`、`hp-qpdl3-jbig1` | 任何自动匹配路径都不可达，主机测试对该不变量有断言；`brother-dcp-l2548dw` 会发送 PCL-XL 双面页属性，并对自身设备 ID 宣告双面（实机出纸未验证） |

<details>
<summary>展开查看 Canon 配置系列与 CAPT 驱动 ID</summary>

- Canon BJL 平板系列：MG2400、MG2500、MG2900、MG3000、E460、E470、E3100、TS3100、MP230/250/270/280/490/493/495、MX340/350/360/410/420（仅玻璃板）。
- 仅打印配置包括 P200、iP2700/iP2800 系列。系列名不保证每个地区型号都可用。
- CAPT 驱动包括 `canon-capt`（LBP2900）、`canon-capt-lbp3000`（LBP3000）、`canon-capt-v3`（LBP3010/3018/3100）和 `canon-capt-lbp6000`（LBP6000/6018）。RAW 请求须以支持的 CAPT 查询开头。仅 LBP3000 已通过模拟双向作业，Windows 原厂驱动及真机出纸待验证。
- USB 直连**一次接一台打印机**，结合精确 VID:PID、IEEE 1284 身份/命令字段及受支持接口选择驱动；设备已枚举仍可能没有可用编码器。

</details>

## USB 打印和扫描排队

普通模式下，同一台 USB 一体机的工作台／AirPrint 打印、RAW 9100 和网页／eSCL 扫描共用一个入口队列，先到先等，设备释放后自动开始。工作台会显示「扫描已排队」，也可取消等待。长作业不抢占；等待上限 90 秒，队列满、设备拔掉或等待超时会返回失败，不会自动重发。

等待的是已提交的请求，不是离线文件存储：浏览器或客户端需要保留连接。仍只接受一个未完成的 IPP 作业、一个已提交执行的扫描请求；这不是多文档后台打印队列。USB/IP 实验模式的 Windows 原厂作业不经过该调度。

## 虚拟 USB（USB/IP）

普通硬件固件默认在 TCP `3240` 启动 USB/IP 服务，可在设备设置中开关且重启后保持；专属 USB/IP 构建禁用云端 CUPS 回退。USB/IP 通信未加密，请仅在可信局域网使用并配置访问白名单，切勿暴露到公网。参见 [启用方式和 Windows 验证步骤](docs/usbip.zh-CN.md)。

## 工作台与网络目标

- 首页可直接切换 600 / 300 dpi 和 RGB 状态灯。文件打印（`/#/printer`）用于选文件和预览，任务记录（`/#/history`）列出桥接器返回的打印作业和当前浏览器保存的扫描件。已发送不能确认出纸。
- 维护与更新（`/#/maintenance`）集中提供固件升级、USB 诊断、设备健康、重启和恢复设置。手机端从「更多」进入。
- **默认打印机**（`/#/printers`）：USB / 网络 TCP 9100 免重启切换，系统 AirPrint 使用此目标。应按打印机实际语言选择 `generic-pcl5e`、`generic-ps` 等匹配编码器，端口可连接不等于兼容。
- **工作台打印机**：保存一台受支持 USB 目标及最多 **四台 RAW 网络目标**，每次文件打印独立选择。工作台 IPP 一次处理一项作业；额外队列不单独广播、不转发 IPP-only 目标。打印桥的 9100 入站仍直通 USB。
- **扫描仪**（`/#/scanner`）：独立选择 USB / 网络 **eSCL**（ESP32 支持 HTTP 及 443 端口 HTTPS，不支持 ADF）；网络扫描不会新增 USB 扫描驱动。
- **设备设置**（`/#/settings`）：管理发现名称、主机名、DHCP/静态 IPv4、打印/扫描白名单。网络配置变更会重启；普通模式下白名单无需重启，对新请求生效；USB/IP 模式下局域网页面只读，修改需回到配网热点。
- 白名单默认关闭，最多 **12 条 IPv4 / IPv6 / MAC 规则**，分别授权打印、扫描。MAC 依赖同链路 ARP/NDP 解析，不能可靠识别跨路由设备且可被冒用，不是身份认证。可从配网热点 **`/access`** 恢复访问。

## HP 冷启动固件

部分 HP 激光机断电后需要重新下发 RAM 固件。OnePrint 可以缓存用户上传的 `.dl` 文件，再通过 USB 下发。**这是打印机 RAM 固件，不是 ESP32 OTA 固件。** 安装包不包含此文件。

1. 打开 **打印机管理 → 冷启动打印机固件槽**。已连接时按 USB 自动选型；未连接时手动选型号。
2. 上传有权使用的 `ACL/PJL` `.dl` 固件文件，支持显式选定 **HP LaserJet 1018 / 1020 / 1005 / P1005 / P1006 / P1007 / P1008 / P1505** 八款冷启动机型。裸 ELF（`.img`）等不可直推封装及型号冲突会被自动拦截；HP LaserJet 1020 同时核验运行时 `FWVER:20080222`。
3. 后续冷启动优先使用本地缓存，打印任务等初始化确认后再走 USB。未保存过偏好时默认开启后台匹配，保留显式关闭的设置。匹配仍需相应型号授权和签名清单校验。打印机 RAM 固件 API 与 ESP32 签名 OTA API 完全分开。**「已下发，待确认」表示尚未放行打印**；固件就绪也不代表实际出纸。
4. 更换文件时，在原 `prn_fw` 分区内先写备用槽并回读校验，再启用新缓存；仍只有一份文件生效。旧板没有合适的分区时，页面会说明原因。

见[使用和迁移说明](docs/hp-coldboot-safety.md)及[本轮验证记录](docs/hp-coldboot-optimization-validation.md)。HP 实机冷启动和完整出纸仍待验收。此功能需要 OnePrint 接管 USB，在独占 USB/IP 模式不工作。

## 硬件与按键

| 接线 | 用途 |
| :--- | :--- |
| **COM / UART** | 电脑烧录、115200 波特率串口日志 |
| **原生 USB / OTG** | 连接打印机；按原理图提供 VBUS |
| **GPIO48 WS2812** | RGB 状态灯，独立于红色电源灯 |
| **可选 SSD1315 OLED** | `VCC → 3V3`、`GND → GND`、`SCL → GPIO41`、`SDA → GPIO42`，上电前接好 |
| **可选按键** | `GPIO4 ↔ GND` 与 BOOT 同功能；`GPIO5 ↔ GND` 为 `on_user_button()` 扩展入口 |

| BOOT / GPIO4 操作 | 动作 |
| :--- | :--- |
| OLED 休眠时短按 | 仅唤醒屏幕 |
| 空闲且屏幕亮起/无屏幕时短按 | 开始扫描 |
| 空闲时双击 | 打印内置测试页 |
| 作业中长按约 2 秒 | 取消作业 |
| 空闲长按 3–5 秒后松开 | 解锁裸 `.bin` OTA 2 分钟，通过串口读取一次性验证码 |
| 空闲长按 ≥ 6 秒后松开 | 重启进入配网热点 |

状态灯：**蓝色慢闪**＝连接中，**蓝色常亮**＝配网；**黄色**＝在线但没有受支持的 USB 打印机；**绿色常亮/闪烁**＝USB 就绪/打印；**青色闪烁**＝扫描；**紫色慢闪/快闪**＝裸 OTA 解锁/更新与验证（**勿断电**）；**红色闪烁**＝近期失败；**白色短闪**＝识别打印机请求。黄色表示 USB 状态，不代表网络目标不可用。

<details>
<summary>展开查看实物接线与工作台截图</summary>

<p align="center">
  <img src="docs/IMG_3577.jpeg" alt="OnePrint 打印桥实物与外壳" width="76%" />
  <img src="docs/amazon.png" alt="双 USB 接口 ESP32-S3 开发板示例" width="42%" />
  <img src="docs/IMG_3538.jpeg" alt="COM 串口连接" width="42%" />
  <img src="docs/IMG_3568.jpeg" alt="SSD1315 OLED 接线与状态显示" width="76%" />
</p>

| 工作台概览 | 文件打印 |
| :---: | :---: |
| ![工作台](docs/screenshot-workbench.png) | ![打印](docs/screenshot-printer.png) |
| **网页扫描** | **本地文件** |
| ![扫描](docs/screenshot-scanned.png) | ![文件](docs/screenshot-files.png) |
| **文档处理** | **USB 诊断** |
| ![文档处理](docs/screenshot-process.png) | ![USB 诊断](docs/screenshot-usb-diag.png) |

</details>

## 网页固件更新（OTA）

**先核对板型、镜像配置与验证状态。** OnePrint 文件名、源码版本号或构建成功，都不等于客户发布验收通过。

| 包类型 | 使用方式 |
| :--- | :--- |
| **签名 `.espota`** | 打开 `/update`；要求高于当前 `MAJOR.MINOR.PATCH`，且由设备已信任的密钥签名，无需 BOOT/串口授权 |
| **未签名应用 `.bin`** | 物理维护流程：空闲长按 BOOT 3–5 秒，串口读取验证码（120 秒、最多 5 次），在 `/update` 上传 |
| **手动 OTA `.zip`** | 先解压，仅上传应用 `.bin`，不要上传 ZIP |
| **整片合并镜像 / QEMU 镜像** | **不得用于 OTA；QEMU 镜像也不得刷入实机** |

应用内部构建名仍为 `build/usb_host_probe.bin`。分发命名约定为 `OnePrint-esp32s3-n16r8-<版本>-ota-unsigned.bin` / `-ota-manual.zip`，不代表已有对应正式下载包。改名不改变签名信任、镜像身份或已保存设置。

已取得有效签名包时，也可使用：

```powershell
python tools/signed_ota.py oneprint.local next.espota
# 配置了 LAN_TOKEN 时，使用工具的 --token 选项提供口令。
```

HTTP `202` 仅表示已接受，需查看 `/update/status` 的**目标版本、切换后分区及 `valid`**。服务稳定约 20 秒后确认；180 秒内未确认会回滚。OTA 保留 NVS。签名包需要匹配的维护者密钥；`tools/sign_ota.ps1` 依赖原 Windows CNG 密钥容器环境，仅克隆代码不能生成设备信任的签名。

## 故障排查

| 现象 | 优先检查 |
| :--- | :--- |
| **网页访问不了** | 同一局域网、原有 IP/主机名、路由器客户端列表、访客隔离；`.local` 失败先用 IP，静态 IP 错误可按 BOOT 配网恢复 DHCP |
| **“打印机不再可用”** | 先检查打印桥能否访问及 USB 诊断，再看匹配驱动、作业终态和客户端发现，不直接归因为 Wi-Fi |
| **检测到 USB，但没有内置驱动** | 枚举不等于编码器支持。记录机型、VID:PID、已接管接口和驱动，不要强套其他 Canon/HP 配置 |
| **App 走 9100 能打，AirPrint 不能** | App 可能提供自身编码器。请检查 AirPrint 使用的内置驱动和 USB 回传端点 |
| **只打印四分之一 / 一半** | 检查最终作业错误、USB 供电/数据线、机型/编码器和分辨率；重启前记录失败阶段与端点，仅提供不含文档的诊断元数据 |
| **MG2580S 扫描停在 0 行 / `StartJob`** | 属已知初始化失败；两端保持供电，仅重插打印机 USB 数据线，识别后重试。此操作是恢复尝试，不是兼容性修复 |
| **HP 显示已缓存仍不能打** | 看型号绑定、当前连接是否仍需固件及独立 USB 下发状态；缓存/历史成功不证明当前打印成功 |

工作台进入 **USB 诊断**，或打开 **`/usb-diagnostics.html`**（API：`GET /api/usb-diagnostics`），查看最近 **32 条** USB 事件及失败阶段/端点。该页只读，不显示设备序列号、Wi-Fi 凭据或文档内容，也不提供原始串口日志、重启或烧写入口。

## 当前状态与已知问题

- **历史实机记录，不代表当前候选验收**：MFC-7360 在 `0.3.18-brother-tail` 测通 A4 / 150 dpi 平板流式扫描，`0.3.19-zh-ui` 记录一次 iPhone AirPrint 单页成功；`0.3.20-workbench` 完成签名 OTA 与启动确认，但该次未重复打印/扫描。300/600 dpi 扫描、Windows 9100 出纸及先前偶发“打印机不再可用”的原因仍待验收。
- **待实机验收**：MFC-7360N、G1810、CAPT 各型号、HP 冷启动下发及网络打印机出纸。MG2580S 仍有上文的扫描初始化故障。
- **完整 native 集成尚未全通过**：仍记录有 IPP Everywhere JPEG 失败、URF/PWG 输出差异、扫描 unread bytes 违规，以及 `components/airprint/ipp.c:189` 的 UBSAN NULL 参数诊断。
- **通用 QEMU 验收仍未通过**：曾观察到 600 dpi IPP 失败/停滞及 300 dpi 扫描内存不足；请按日期与镜像查阅记录，不拼接不同轮次的结果。QEMU 不覆盖实体 USB OTG 或打印机 RAM 固件下发。

[本轮 HP 冷启动验证](docs/hp-coldboot-optimization-validation.md)、[历史 HP 验证](docs/hp-coldboot-validation.md)、[CAPT 验证](docs/capt-validation.md)和[工程记录](AGENTS.md)分别说明专项通过、总体遗留失败与实机证据。某个子集通过或主分支 CI 绿灯不能覆盖上述限制。

## 安全与隐私

- **仅用于可信局域网**，不要把 IPP、9100、HTTP、扫描、诊断或 OTA 映射到公网。HTTP/RAW 流量不加密。
- 设备联网后自动登记。新登记成功后默认启用诊断、签名 OTA 和签名适配配置，工作台不展示远程管理入口。升级保留已有授权范围和关闭状态。在线转换仍须对本次页面单独确认。
- 局域网管理员保护默认未启用，以兼容旧设备。启用后，网络、白名单、云支持、打印/扫描目标修改、队列修改、冷启动固件写入、重启/恢复设置及 USB 诊断均需要登录。首次启用或重设管理员密码：先在配网热点修改默认热点密码，再现场长按 BOOT 进入私有热点，打开 `/admin`，验证热点密码并设置独立管理员密码（16–63 个可打印 ASCII 字符，建议使用密码管理器随机生成）。恢复出厂设置（工作台「维护与更新」触发、按住第二按键上电，或连续 3 次启动崩溃恢复）会清除已保存的 Wi-Fi（`wifi_v2`/`wifi_v1`）、打印/扫描目标、多队列、白名单、默认 DPI、指示灯、USB/IP 开关、云端凭据（`cloud_v1`）及在线固件鉴权凭据与开关（`printer_fw_auth`、`printer_fw_auto`），但**故意保留**自定义配网热点密码（`ap_pass_v1`）和管理员密码（`lan_admin`）以防止物理接触者抹除管理保护；若遗忘自定义热点密码，需通过 USB 串口擦除 NVS 或从 `0x0` 重刷完整镜像恢复。日常登录与改密在工作台「设备设置」完成，无需按键。普通打印、扫描、队列选择及签名 OTA 保留原授权规则。局域网页面使用 HTTP，仅在可信网络使用；不要将其暴露到公网。IP/MAC 白名单不是身份认证。
- OTA 签名验证发布者，不验证上传者。请在配网热点开启时修改默认热点密码。
- Wi-Fi 设置保存在 NVS，默认未启用 Flash 加密。不要分享整片 Flash 备份、`.env` 或生成的 `src/local_config.h`。
- 配网模式不开放正常打印、扫描与 OTA 服务。本地文件库属于当前浏览器；报障不要附上私人文档/扫描内容。

## 开发与测试

### 构建与烧录

先激活 ESP-IDF 环境，在仓库根目录运行 Windows 构建：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\build-n16r8.ps1
```

构建从 `.env.example` / 本地 `.env` 生成配置并打包网页。Wi-Fi 字段可留空走手机配网；`RAW9100=0` 关闭 RAW，`LAN_TOKEN` 为可选口令，`MODE=dev` 为模拟设备而非真实出纸。参见 [.env.example](.env.example)、[platformio.ini](platformio.ini)。

实机应用为 `build/usb_host_probe.bin`，烧录偏移见 `build/flash_args`，配合已激活的 ESP-IDF 工具或已配置的 PlatformIO 上传流程使用。**从 `0x0` 写入整片合并镜像可能覆盖 NVS**；已配网设备优先 OTA，或分段烧录时明确保留 NVS。构建脚本本身不提供客户发布验收。

### 宿主机与网页检查

宿主机套件需 POSIX 环境及对应原生构建依赖。以下命令均从仓库根目录执行，模拟服务独占一个终端：

```bash
make -C host
(cd host && mkdir -p out && ./airprint_host)  # 本机模拟服务：http://localhost:8631/
```

另开终端，仍从根目录执行：

```bash
(cd web && npm ci && npm run dev)
# 不启动开发服务，仅检查网页源码：
(cd web && npm run test && npm run check && npm run build)
# 完整宿主机/协议/浏览器回归（需额外测试依赖）：
GUTENPRINT=1 AIRPRINT=1 WEB=1 tools/run_tests.sh
```

### QEMU

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\build-n16r8.ps1 -Qemu
python tools/qemu_bridge_smoke.py <path-to-qemu-system-xtensa> --check-timeout
```

实机产物位于 **`build/`**，仿真配置位于 **`build-qemu*/`**，不可混用。`-Provisioning`、`-Brother`、`-Brother7470D` 等配置与更多测试流程见 [AGENTS.md](AGENTS.md)。以上是运行方法，不是当前完整套件已通过的声明。

## 参与开发与参考

机型配置和共享编码器在 [components/printers](components/printers)，通过 `printers.c` 注册；原生测试在 [host](host)，平台适配在 [src](src)，工作台在 [web](web)。新增支持需补回归测试，并区分目录、合成、独立参考、仿真和**实机**证据。新增协议需要真实编码器与传输处理，不是增加型号名或 PPD 就能支持。

先看[兼容性审计](docs/printer-compatibility.md)、上文各机型文档及 [AGENTS.md](AGENTS.md)。不要提交凭据、厂商固件二进制或私人打印/扫描样本。

## 许可证与致谢

项目采用 [MIT License](LICENSE)。协议研究参考 [Gutenprint](https://gimp-print.sourceforge.io/) 与 [SANE](http://www.sane-project.org/)；内嵌 JPEG DCT 改编自 Independent JPEG Group 的 `jfdctint.c`。网页使用 [Svelte](https://svelte.dev/)（MIT）、[PDF.js](https://mozilla.github.io/pdf.js/)（Apache-2.0）。第三方打印机 RAM 固件另受其使用权约束，不随项目分发。

\n
