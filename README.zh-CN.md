<div align="center">

<img src="docs/banner.svg" alt="OnePrint · ESP32-S3 局域网打印/扫描桥" width="100%" />

<br/>

[![目标硬件](https://img.shields.io/badge/Hardware-ESP32--S3--N16R8-E7352C?style=for-the-badge&logo=espressif&logoColor=white)](sdkconfig.defaults)
[![固件版本](https://img.shields.io/badge/Version-v0.3.21--workbench-0EA5E9?style=for-the-badge)](CMakeLists.txt)
[![CI 状态](https://img.shields.io/github/actions/workflow/status/OnelongX/ESP32-S3-PrintServer/ci.yml?branch=main&style=for-the-badge&label=CI)](https://github.com/OnelongX/ESP32-S3-PrintServer/actions/workflows/ci.yml)
[![支持协议](https://img.shields.io/badge/Protocols-AirPrint%20%7C%20RAW%209100%20%7C%20WebScan-14B8A6?style=for-the-badge)](#支持协议一览)
[![安全升级](https://img.shields.io/badge/OTA-ECDSA%20P--256%20Signed-8B5CF6?style=for-the-badge)](#网页固件更新ota)
[![License](https://img.shields.io/badge/License-MIT-22C55E?style=for-the-badge)](LICENSE)

**把 USB-only 佳能 PIXMA / 兄弟 Brother 打印一体机接入无线局域网，实现免驱 AirPrint 打印、TCP 9100、网页扫描与手机 PDF 拼版**

**[English README](README.md)** | 简体中文完整指南

[协议功能](#支持协议一览) · [实机状态与已知问题](#当前状态与已知问题) · [支持机型](#这三个机型的支持状态) · [热点配网](#手机热点配网) · [状态灯与按键](#板载状态灯) · [网页 OTA](#网页固件更新ota) · [构建与 QEMU 验证](#构建与接线)

</div>

---

# OnePrint · ESP32-S3 局域网打印 / 扫描桥

基于 [ngxson/esp32-usb-to-airprint](https://github.com/ngxson/esp32-usb-to-airprint)（MIT，上游基准提交见 [`UPSTREAM_REVISION`](UPSTREAM_REVISION)）。在保留原生 AirPrint、AirScan 和网页工作台基础上，新增 **TCP 9100 (RAW/JetDirect)**、**中文全功能工作台**、**手机 WPA2 热点配网**、**只读 USB 诊断**、**ECDSA P-256 签名 OTA** 与 **Brother MFC-7360 / 7470D 驱动**（独立目录维护，不改动现有 `mfc7360-console`）。

<p align="center">
  <img src="docs/IMG_3577.jpeg" alt="ESP32-S3 打印桥实物与外壳" width="84%" />
</p>

| 工作台概览（`#/`） | 文件打印与作业队列（`#/printer`） |
| :---: | :---: |
| <img src="docs/screenshot-workbench.png" alt="工作台概览页面" width="100%" /> | <img src="docs/screenshot-printer.png" alt="打印控制页面" width="100%" /> |
| **网页流式扫描（`#/scanner`）** | **浏览器本地文件库（`#/files`）** |
| <img src="docs/screenshot-scanned.png" alt="扫描结果页面" width="100%" /> | <img src="docs/screenshot-files.png" alt="文件管理页面" width="100%" /> |
| **文档处理与证件正反拼版（`#/process`）** | **独立只读 USB 诊断（`/usb-diagnostics.html`）** |
| <img src="docs/screenshot-process.png" alt="文档处理页面" width="100%" /> | <img src="docs/screenshot-usb-diag.png" alt="USB 诊断独立页面" width="100%" /> |

---


## OnePrint 名称与升级兼容

新默认构建的 AirPrint 发现名称为 **OnePrint**，默认地址为 **`oneprint.local`**，配网热点为 **`OnePrint-Setup-XXXXXX`**。已保存的发现名称、主机名及自定义 `.env` 编译配置继续优先，**升级不会自动改掉旧设备名称**。旧设备仍可用原 IP／地址访问，在「设备设置」或配网页中手动修改；已保存的名称字段留空时使用固件默认值。

对客户分发的后续 OTA 测试文件采用 `OnePrint-esp32s3-n16r8-<版本>-ota-unsigned.bin` / `-ota-manual.zip` 命名。ZIP 需先解压，仅将应用 `.bin` 按物理授权流程上传。为兼容旧版升级，内部构建名 `usb_host_probe.bin`、镜像标识、签名信任锚、接口／认证标识及配置存储格式保持不变。**改名不代表增加机型支持或解决已有验收问题**；先前已生成的测试包不变。

## 支持协议一览

| 功能 | 客户端配置 | 对 USB 打印机的要求 |
| :--- | :--- | :--- |
| **RAW / JetDirect** | Windows：添加标准 TCP/IP 端口（填 ESP32 的 IP）、协议 **RAW**、端口 **9100**、关闭 SNMP 状态查询，选择打印机对应原厂驱动 | USB 打印机类 **`7/1/1`** 或 **`7/1/2`**；发送的是驱动生成的打印机数据，不是 PDF 或普通文档。只做单向输出，不转发打印机状态或响应 |
| **AirPrint / IPP / 安卓 Mopria** | iPhone、iPad、Mac 及 Android 系统原生打印服务直接发现 `OnePrint`（IPv4/IPv6 Link-Local 双栈 mDNS + `URF` / `pwg-raster`） | 支持自动识别 **USB 直连（默认）**，也支持在网页后台切换为 **局域网 TCP 9100 桥接**，让老网口/老 Wi-Fi 打印机秒获 AirPrint 与安卓打印能力（见下文） |
| **AirScan / eSCL、网页扫描** | 在 Mac「图像捕捉」选择扫描仪，或浏览器访问 `http://oneprint.local/`；支持 **彩色 / 单通道黑白灰度 JPEG**、**纸底提白增强** 与 **多页连扫一键合并 PDF** | **USB 扫描**（Canon / 指定 Brother 平板）与 **网络扫描（HTTP eSCL / AirScan）** 与打印目标完全解耦：除非同时指向同一台 USB 设备，否则打印与扫描**互不冲突、可并行工作**（🧪 网络 eSCL 已过宿主机回环与并发单测；暂仅支持 HTTP eSCL，不支持 HTTPS 与 ADF） |

> [!NOTE]
> 未知机型不会广播 AirPrint/AirScan，也不会通过 IPP 或板载测试页发送 Canon 数据。若其 USB 打印接口为 `7/1/1` 或 `7/1/2`，仍可尝试由电脑原厂驱动生成数据后走 **9100** 打印。上游实机验证的是 Canon **MG2550S**；兼容表中的其他机型标记不代表已经在本板完成真机验收。

---

## 当前状态与已知问题

- **G1810 实验性打印配置**：新增 `canon-g1010`，识别所报告的 `04a9:183c`，使用 Gutenprint G1000 的墨仓协议参考，不是 MG2500 别名；不声明扫描或墨水测量。**尚未验证 G1810 实机出纸，也未刷入设备**。手机 App 通过 9100 成功不等于内置 AirPrint 驱动已验证；LBP3000/CAPT 问题另行定位。[诊断与验证边界](docs/canon-g1010-experimental.md)。


- **实机（Brother MFC-7360）**：A4 / 150 dpi 平板流式网页扫描在 `0.3.18-brother-tail` 实机测通；`0.3.19-zh-ui` 实机记录到一次 iPhone AirPrint 作业成功完成一页；`0.3.20-workbench` 已通过签名 OTA 在连接 MFC-7360 的 ESP32 上启动并确认（`ota_1` `valid`，页面与本地构建一致），未在 `0.3.20` 这次更新中重复发起实机出纸/扫图。**300/600 dpi 扫描、Windows 9100 实际出纸及先前偶发提示「打印机不再可用」的原因仍需独立验收。**
- **待验证机型**：**Brother MFC-7470D** 已通过宿主机与 QEMU 仿真，尚待实机打印与扫描验收；**Canon MG2580S** 直连电脑可扫描，但 ESP32 当前实测在扫描初始化 `StartJob` 阶段失败；**网络打印机转发（TCP 9100，`generic-pcl5e` / `generic-ps`）** 已通过宿主机回环 9100 与浏览器配置切换 E2E 验证，待实机网络打印机出纸验收；Brother 仅提供网页扫描，不发布 AirScan/eSCL。
- **工作台核心特性（`0.3.21-workbench`）**：
  - 支持在 **`#/printer`「默认打印机（AirPrint）」** 与 **`#/scanner`「扫描仪连接方式」** 分别免重启切换 **USB** 与 **网络（TCP `9100` 打印 / HTTP `eSCL` 扫描）**（NVS 分别持久化）；网络打印与 USB 扫描、USB 打印与网络扫描、网络打印与网络扫描**均不冲突，可并行运行**；
  - 修复前端文档缓存引用计数竞态，多源文件并发缩略图渲染与 PDF 导出不再误报「源文件或页面不可用」；客户端 URF 分块降至 256 KiB 且同页不重复栅格化，降低手机端大图内存峰值；
  - 新增**黑白单通道灰度 JPEG**、**文档白底增强**（网页实时流处理 + 文档处理单页后处理）与**多页连扫一键合并 PDF**；
  - 支持在 `.env` 配置可选 **`LAN_TOKEN`** 口令（恒定时间校验），保护 `/update*` 与 `/scan/*` 操作，同时开启 IPv6 Link-Local + 双栈监听加快苹果设备 mDNS 解析；
  - 上传解码与 IndexedDB 写入解耦——存储写入失败时仍可基于原始浏览器 Blob 预览并提交打印；严格区分 IPP 请求成功与作业终态，`/events` SSE 断线自动降级轮询并在恢复后切回。

---

## 联网后的工作台与 USB 诊断

从 `0.3.9-workbench` 起，同一局域网内用手机或电脑打开打印桥 IP 即可进入全中文工作台：

- 首页建议先确认 **「打印桥在线 → 驱动已匹配 → 扫描接口状态」**；「接口已识别」仅代表 USB 枚举握手成功，不等于扫描流程必然通过。
- 首页点击「文件打印」「网页扫描」仅打开配置面板，不会误触发立即出纸或扫图；「本地文件」与「文档处理」数据保存在当前浏览器本地存储，手机端左上角可随时返回工作台主视图。

### 只读 USB 诊断（`/usb-diagnostics.html`）

在同一可信局域网打开 **工作台 → USB 诊断**，或直接访问 `http://<打印桥IP>/usb-diagnostics.html`（只读 API：`GET /api/usb-diagnostics`）：

- 独立只读诊断页（新开标签页，不会打断当前标签页的流式扫图），无需连接电脑串口或开启调试模式，页面可见时每 3 秒刷新一次。
- **排错顺序**：先看「发现 USB 设备」与 `VID:PID`，再看打印/扫描接口接管及匹配驱动。已枚举但无内置驱动 ≠ 没插线；无新记录 ≠ OTG 转接头一定无供电。
- 保留开机后最近 **32 条**事件及首次失败的精确阶段与 USB 端点；若 Brother 在「读取图像」阶段报错，请在重启前查看同时刻的 **Brother 读图** 事件（会给出首个违规记录原因、已完成行数及声明长度，无需转发扫描原件）。
- **隐私安全**：绝不输出设备序列号、原始串口日志、Wi-Fi 凭据、文件名或任何文档/扫描内容，不提供远程解锁、重启或烧写入口。

---

## 这三个机型的支持状态

同一个固件内置全部驱动，USB OTG **一次接一台**，换机免刷固件。下表列出了固件已实现并经软件/仿真验证的能力，**实际真机验收状态请严格对照上文「当前状态与已知问题」**：

| 机型 | TCP 9100（Windows） | AirPrint / IPP | 网页扫描 / eSCL |
| :--- | :--- | :--- | :--- |
| **Canon PIXMA MG2580S** | 使用该型号原厂驱动；**需真机确认 USB 接口含 `7/1/1` 或 `7/1/2`**（仅有 `7/1/3` 时不支持 RAW） | 映射 MG2500 系列驱动，彩色单面，A4/Letter、300/600 dpi | 已接入 Canon 平板彩色 JPEG；当前实测 `StartJob` 阶段失败，待排障与真机测通 |
| **Brother MFC-7470D** | 使用原厂驱动或 BR-Script 驱动；待实机验收 | 独立 BR-Script3 / PostScript 驱动，黑白单面，A4/Letter、300/600 dpi；暂不支持双面 | 已接入平板网页扫描，待实机测通；不发布 AirScan |
| **Brother MFC-7360 / 7360N** | 使用原厂驱动；待实机验收 | [HBP 驱动](docs/brother-mfc7360.md)，黑白单面，A4/Letter、300/600 dpi（7360 曾测通 iPhone 单页；7360N 待验收） | **7360 实测通过 A4 / 150 dpi 平板流式扫图**，300/600 dpi 与 7360N 待验收；不发布 AirScan |
| **通用标准协议 / 商用及桌面机型** | 支持 USB **IEEE 1284 `CMD:` 自动匹配**、**USB `7/1/4` IPP-over-USB**、网络 **SNMP v1 自动探测**、HP 1020/1018/P1005/P1505 **用户冷启动固件槽 (`prn_fw`)** 与 **佳能 CAPT v2/v3 双向 USB (`canon-capt` / `lbp3000` / `v3` / `lbp6000`)**（已在宿主机单元测试 + Hi-SCoA/CAPT 双向回环 + `jbgtopbm` 独立解码与 CI 闭环校验，🧪 待实机逐款验收） | 内置 **PCL5e**、**PCL 6 / PCL-XL**（黑白/彩色）、**PostScript L2**、**PCLm**、**IPP / PWG Raster**、**Brother 通用 HBP (`generic-brlaser`)**、**Epson ESC/P-R**、**Samsung/Xerox SPL2 (`QPDL`)**、**HP ZjStream (`hp-zjstream` · 1020/1018/1005/1022/M1319f)**、**HP ZjStream Pro (`hp-zjstream-pro` · P1102/P1102w/P1106/P1108/P1566/P1606dn/M1132/M1136，需先在电脑关闭 HP Smart Install 虚拟光驱)**、**HP XQX (`hp-xqx` · P1005/P1006/P1505/M1005/M1212nf)**、**Canon CAPT (`LBP2900/3000/3010/3018/3100/6000/6018`)**、**ESC/POS (58/80mm)**、**TSPL**、**ZPL II** | 仅限桥接打印 |

- 资料参考：[佳能 MG2580S/MG2500 操作指南](https://www.canon.com.cn/supports/download/simsdetail/MT00000152.html) · [Brother MFC-7470D 规格](https://support.brother.com/g/b/spec.aspx?c=as_ot&lang=en&prod=mfc7470d_as_cn) · [Brother 网页扫描与真机验收记录](docs/brother-web-scan.md)（首次网页扫描建议选「玻璃板、A4、150 dpi」）。

### 当 MG2580S 扫描停在 0 行时

若网页扫描显示阶段停留在 `StartJob`（例如端点 `0x88`）并提示重接 USB：请保持打印机和 ESP32 供电，**仅拔插打印机的数据线**（期间固件会自动拒收新打印/扫描任务以防命令重发），重新识别后再试，无需清除 Wi-Fi 配网。

---

## HP 打印机冷启动固件（待分机型实测）

部分 HP LaserJet（例如 1020 / 1018）断电后需要重新加载打印机固件。这不是 OnePrint 自身的 OTA。连接打印机后，在工作台「打印机 → HP 打印机冷启动固件」确认自动识别的型号，上传该型号对应的 `.dl` 文件；未接 USB 时可先选型号。请自行确认文件来源与机型，OnePrint 不附带也不自动下载厂商固件。

- 文件绑定到指定 USB 产品 ID；旧版未绑定的文件不会下发，需要重新上传。上传只保存到 ESP32；下发和确认就绪是独立步骤。CRC32 仅用于检查写入后的文件完整性，不是对来源或固件型号的认证。
- 冷启动初始化与其他 USB 作业共用队列，不和打印数据交错。只有设备 ID 报告有效的 `FWVER:` 才放行打印；无法确认时不再盲目重发，可检查打印机、文件和 USB 连接后将打印机断电重开。尚未逐款验证这些机型实际的就绪回报。
- 单槽更换中断后可能需要重传。旧板如果没有 `prn_fw` 分区，普通应用 OTA 不会补上分区表；请参照构建与接线部分准备有对应分区表的固件。

## 工作台设备设置

配网成功后，在普通局域网工作台打开 **「设备设置」**（`/#/settings`），无需按 BOOT 或切换热点：

- **同时管理多台打印机**：`#/printer` →「工作台打印机」可保留一台支持的 USB 打印机和最多四台 RAW 网络打印机。填写名称、IPv4/主机名、RAW 端口（通常 `9100`）及匹配驱动，可测试端口并编辑或移除。配置存放在 ESP32，断电不丢；在每次文件打印时选择目标，无需更改默认打印机。
- **范围**：工作台 IPP 一次处理一项作业，USB 打印和扫描作业不会同时占用一体机，见下文。iPhone 系统 AirPrint 仍使用原来的默认目标，桥的 TCP 9100 入口仍直通 USB；网络队列不额外广播，不转发 IPP-only 打印机，扫描仍用独立的扫描配置。设备打印白名单同样限制新增的工作台队列。

- **名称与网络**：修改 AirPrint 发现名称、`.local` 主机名，或切换 DHCP / 静态 IPv4。保留已保存的 Wi-Fi 凭据。保存有变更的设置会重启打印桥，页面提供重连地址。若新设的 IP 无法访问，可长按 BOOT 回到热点恢复 DHCP。
- **打印／扫描白名单**：默认关闭，最多 12 条规则，可混用 IPv4、IPv6 和 MAC，分别授权打印或扫描。保存后对新请求立即生效，无需重启。选择「MAC 地址」可手动输入，也可以从要授权的设备打开设置，点「添加当前设备」（查不到时不可用）。旧 IP 规则保留；若要让原设备的授权不再跟随旧 IP，请确认 MAC 规则可用后移除旧 IP 规则。

当前未启用管理员鉴权；能访问工作台的局域网客户端也能修改白名单。仅限可信局域网使用，不要映射到互联网。热点内的设置入口仍可用于恢复。

## USB 打印和扫描排队

普通模式下，同一台 USB 一体机的工作台／AirPrint 打印、RAW 9100 和网页／eSCL 扫描共用一个入口队列，先到先等，设备释放后自动开始。工作台会显示「扫描已排队」，也可取消等待。长作业不抢占；等待上限 90 秒，队列满、设备拔掉或等待超时会返回失败，不会自动重发。

等待的是已提交的请求，不是离线文件存储：浏览器或客户端需要保留连接。仍只接受一个未完成的 IPP 作业、一个已提交执行的扫描请求；这不是多文档后台打印队列。USB/IP 实验模式的 Windows 原厂作业不经过该调度。

## 虚拟 USB（USB/IP，实验性）

默认关闭。设置 `USBIP=1`（`MODE=normal`）并重编译后，电脑可尝试通过 TCP `3240` 挂载 USB 一体机；设备白名单中同一条规则必须同时允许打印和扫描。开启后，这台 USB 一体机由透传模式独占，不能同时走 AirPrint、9100 或网页扫描。参见 [启用方式和 Windows 验证步骤](docs/usbip.zh-CN.md)。

## 手机热点配网

1. **连接初始热点**：首次开机无已保存 Wi-Fi 时，板子会开启 **`OnePrint-Setup-XXXXXX`** 热点，初始 WPA2 密码为 **`12345678`**（无需接串口查看）。
2. **网页提交路由器凭据**：手机连上热点后（提示「无互联网」选保持连接），浏览器打开 **`http://192.168.4.1/`**（非 HTTPS）。在列表中选择 **2.4 GHz** Wi-Fi 并输入密码（找不到可点「重新搜索」或「手动添加 / 隐藏网络」）。设备测试连接并取得 IPv4 地址后才写入 NVS；失败可重试，不会覆盖原有配置。默认 DHCP；初次配网也可展开「高级：IPv4 与设备名称」。
3. **改回日常上网**：配网成功后页面会短暂提示局域网 IP，热点自动关闭；手机切回同一 Wi-Fi 后访问配网页显示的 IP，或通过 `<主机名>.local` 打开网页（默认 `oneprint.local`）。
4. **修改热点默认密码**：建议首次配网即点击页底 **「热点管理 · 修改热点密码」**（`http://192.168.4.1/manage`），修改 8–63 位 WPA2 密码，避免他人近场蹭连。该入口仅在热点开启期间可用。
5. **重新触发配网**：板子空闲时（OLED 若熄灭先短按唤醒），长按 **`BOOT` 约 6 秒后松开** 即可重启并开启热点（或开机旧网络 30 秒连不上也会自动开启）。

6. **通过配网热点修改或恢复 IP、发现名称**：进入配网热点后，点「修改已保存网络的 IP 与设备名称」，无需重新输入 Wi-Fi 密码。选 DHCP 自动获取；或选静态 IPv4，填写未占用的同网段地址、掩码与网关，DNS 留空时使用网关。建议从 DHCP 地址池外选址或先在路由器预留地址。发现名称支持中文（最多 63 个 UTF-8 字节），用于 AirPrint/IPP 和支持 eSCL 的机型发现；主机名用于 DHCP 和 `<主机名>.local`（最多 32 个字母、数字或连字符）。两项都可留空使用默认值。旧配网记录升级后仍可用，不会自动改名。静态地址不能填与热点相同的 `192.168.4.1`，格式检查也不保证地址未被占用。如果新地址无法访问，可再长按 BOOT 进入配网并切回 DHCP。
7. **通过配网热点恢复设备访问控制（默认关闭）**：连接 `OnePrint-Setup` 后，打开 `http://192.168.4.1/access`。可保存最多 12 条 IPv4 / IPv6 / MAC 客户端地址，每条可分别允许打印和扫描。添加地址后，选择「开启」，保存并点「返回已保存的 Wi-Fi」；关闭时可保留名单备用。名单保存到设备，重启后仍生效。启用后，未获权限的设备不能用 AirPrint/IPP（包括网页打印）、TCP 9100、网页扫描或 eSCL/AirScan；但仍可能通过 Bonjour 看到打印桥。这个功能不新增扫描协议支持，也不影响本机按键操作。

   MAC 规则使用连接所在接口的 IPv4 ARP / IPv6 邻居缓存识别同一二层网络的客户端；换 IP 不用重新添加，但跨路由、访客隔离、无法解析邻居或轮替 MAC 时不能依赖它。iPhone 可使用当前 Wi-Fi 的固定私有地址，不用关闭隐私功能。解析失败时不会按 MAC 放行，独立匹配的 IP 规则仍然有效。MAC 可被冒用，不是身份认证。请先更改配网热点默认密码，不要把服务暴露到互联网。若填错仍可按 BOOT 回热点修正或关闭。

> [!NOTE]
> Wi-Fi 凭据保存在板子 NVS 分区，默认未开启 Flash 加密，请勿公开分享包含个人配置的整片闪存备份。配网热点开启期间不开放 9100、AirPrint、eSCL 与 OTA 服务。

---

## 板载状态灯

GPIO48 上的一颗 **WS2812 RGB 灯** 用颜色和节奏指示系统状态（独立电源红灯常亮不变）：

| RGB 灯状态 | 当前工作模式 |
| :--- | :--- |
| 🔵 **蓝色慢闪** | 正在连接 Wi‑Fi，或网络服务尚未就绪 |
| 🔵 **蓝色常亮** | 配网热点（`OnePrint-Setup-XXXXXX`）已开启 |
| 🟡 **黄色常亮** | 已联网，但未检测到已支持的 USB 打印机 |
| 🟢 **绿色常亮** | 已联网，USB 打印机就绪待命 |
| 🟢 **绿色闪烁** | 正在打印（9100、AirPrint 或内置测试页） |
| 🩵 **青色闪烁** | 正在扫描（网页、eSCL 或物理按键） |
| 🟣 **紫色慢闪** | 传统裸 `.bin` OTA 已解锁，等待上传 |
| 🟣 **紫色快闪** | 正在写入 OTA 分区或重启验证新固件，**严禁断电** |
| 🔴 **红色快闪** | 刚刚作业或升级失败（约 3 秒后自动恢复） |
| ⚪ **白色短闪** | 空闲时收到 AirPrint「识别打印机」请求 |

### `BOOT` / 外接按键与可选 OLED（GPIO）

- **`BOOT`（或 `GPIO4` ↔ `GND`）**：短按 1 下 = 扫描（OLED 休眠时首按仅亮屏）；连按 2 下 = 打印测试页；作业中长按 2 秒 = 取消作业；空闲长按 **3–5 秒** = 解锁裸 `.bin` OTA；空闲长按 **≥ 6 秒** = 进入热点配网。
- **`GPIO5` ↔ `GND`**：预留用户按键（位于 `src/main.c` `on_user_button()`）。
- **SSD1315 OLED（可选，需上电前接好）**：`VCC -> 3V3`、`GND -> GND`、`SCL -> GPIO41`、`SDA -> GPIO42`。

<p align="center">
  <img src="docs/IMG_3568.jpeg" alt="SSD1315 OLED 接线与状态显示" width="76%" />
</p>

---

## 网页固件更新（OTA）

### 方式一：免串口签名升级（`.espota`，推荐）

从 `0.3.13-ota-base` 起，在局域网浏览器访问 `/update` 直接上传受信任私钥签名的 `.espota` 包即可，无需按 `BOOT` 或接串口，且全程保留 NVS 配网设置：

```powershell
# 1. 使用内置工具一键推送并等待状态确认
python tools/signed_ota.py oneprint.local next.espota

# 2. 或使用 curl 直接提交裸二进制请求体
$bridge = 'http://oneprint.local'
curl.exe --fail-with-body -H "Content-Type: application/octet-stream" --data-binary "@next.espota" "$bridge/update/signed"
curl.exe "$bridge/update/status"
```

- `HTTP 202` 代表设备验签并写入备用 OTA 分区且准备重启；需查看 `/update/status` 确认 **目标版本号 + 分区已切换 + `valid`** 才算彻底完成（`locked` 表示禁用了未签名裸包，不影响签名 `.espota`）。
- 维护者发布签名包需递增 `CMakeLists.txt` 前三位版本号（防止降级重放），并在原 Windows CNG 密钥容器环境执行：
  `tools/sign_ota.ps1 -Image build/usb_host_probe.bin -Out next.espota`

### 方式二：旧版 / 裸 `.bin` 物理授权维护流程（保留）

1. 连接串口日志（115200 波特率）；空闲状态下长按 **`BOOT` 约 3–5 秒后松开**（RGB 变**紫色慢闪**，串口输出 8 位一次性验证码，2 分钟内有效，错 5 次锁定）。
2. 在局域网打开 `/update`，选择实机应用 **`build/usb_host_probe.bin`**（**切勿选整片合并镜像或 QEMU 版**）并填验证码确认，重启期间勿断电。
3. 新系统需保持 Wi-Fi、IPP 与网页服务稳定运行约 20 秒后确认；若 180 秒内未确认将自动回滚上一分区。

> [!CAUTION]
> **仅限可信局域网使用**：9100、IPP、网页工作台与 `/update` 均走 HTTP 且无账号鉴权，切勿映射到公网。`.espota` 验证发布者签名而不鉴权上传者。

---

## 构建与接线

1. **环境与配置（`.env`）**：首次构建会自动从 `.env.example` 复制生成 `.env`。**Wi-Fi 字段可留空**直接用手机配网；`RAW9100=0` 可关闭 9100 端口；`LAN_TOKEN=...` 可为 OTA 与扫描接口增加可选局域网口令；`MODE=dev` 可不接真实打印机在开发阶段模拟打印与扫图。
2. **Windows N16R8 一键构建**（需已激活 ESP-IDF 环境）：
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\build-n16r8.ps1
   ```
   生成产物位于 `build/usb_host_probe.bin`、`build/flash_args` 及 `build/esp32-print-bridge-n16r8.bin`（也可沿用 `platformio.ini` 走 `pio run -t upload`）。
3. **烧录与 USB OTG 接线**：
   - 电脑接 **`COM`** 口烧录/看日志；打印机接 **`USB`**（OTG）口；确认板子 `USB-OTG` 5 V VBUS 供电跳线符合原理图，切勿盲目短接。
   - **保留 NVS 提醒**：`build/esp32-print-bridge-n16r8.bin` 为从 `0x0` 写入的合并镜像，会清空已保存的 Wi-Fi/热点密码；已配网设备请走分段烧录（按 `build/flash_args` 跳过 NVS）或网页 OTA。
4. **并发与超时边界**：仅当打印与扫描**同时使用 USB 同一台物理设备**时共享 USB 作业锁；**网络打印（TCP `9100`）+ USB 扫描**、**USB 打印 + 网络扫描（HTTP `eSCL`）**、**网络打印 + 网络扫描**均使用独立通道，互不阻塞。TCP 9100 按单连接单作业处理（以 TCP `EOF` 结束），空闲等待上限约 30 秒，USB 持续阻塞约 45 秒终止。

---

## 验证

> [!WARNING]
> **实机镜像与 QEMU 镜像严格隔离**：实机产物在 `build/`，QEMU 产物在 `build-qemu*/`，**绝不可把 QEMU 版刷入真实 ESP32-S3 开发板**。

- **宿主机单元测试与模拟器（无需 ESP32 或真打印机）**：
  ```bash
  make -C host && cd host && ./airprint_host   # 启动本机仿真打印/扫描服务 http://localhost:8631/
  cd web && npm install && npm run dev         # 前端热更新开发（可用 DEVICE=http://<板IP> npm run dev）
  ```
- **QEMU 自动化集成验收**（需本机 `qemu-system-xtensa`）：
  - **基础协议 + 9100 超时回归**：`tools/build-n16r8.ps1 -Qemu` → `python tools/qemu_bridge_smoke.py <qemu路径> --check-timeout`
  - **OTA 切换与异常回滚**：`python tools/qemu_bridge_smoke.py <qemu路径> --ota build/usb_host_probe.bin`（附加 `--ota-rollback` 验证未确认强制回滚）
  - **热点配网与 NVS 保存**：`tools/build-n16r8.ps1 -Qemu -Provisioning` → `python tools/qemu_bridge_smoke.py <qemu路径> --build build-qemu-provisioning --provisioning`
  - **Brother MFC-7470D 全流程**：`tools/build-n16r8.ps1 -Qemu -Brother7470D` → 配合 `--build build-qemu-brother-7470d --expected-7470d-prn host/out/brother-7470d-blank-300.prn`
- **真机收尾验收**：Windows 通过原厂驱动走 RAW 9100 打一页，再用 iPhone 系统打印面板走 AirPrint 打一页；支持扫描的机型用浏览器或 Mac「图像捕捉」扫一张测试页。更多内部协议与架构细节见 [`AGENTS.md`](AGENTS.md)。

<details>
<summary><b>展开查看仓库目录结构</b></summary>

```text
ESP32-S3-PrintServer/
├── components/
│   ├── airprint/      # IPP / AirPrint 与 eSCL / AirScan 协议核心
│   ├── canon_bjl/     # Canon BJL 编码与内置测试页渲染
│   ├── oled/          # 可选 SSD1315 I2C 屏幕 UI
│   ├── printers/      # 机型驱动（Canon PIXMA、Brother MFC-7360 / 7470D）
│   ├── scanner/       # Canon & Brother USB 扫描驱动、JPEG 编码器与扫描服务
│   └── webui/         # 嵌入式前端静态资源封装
├── docs/              # 实物图、工作台截图、矢量横幅与 Brother 技术文档
├── host/              # 宿主机单元测试与零硬件 AirPrint/eSCL 仿真器
├── src/               # ESP-IDF 主工程（USB OTG、Wi-Fi/配网、9100、签名 OTA、LED/OLED）
├── tools/             # build-n16r8.ps1、QEMU 冒烟脚本、P-256 签名与测试工具
└── web/               # Svelte + PDF.js 中文工作台源码与前端测试套件
```

</details>
