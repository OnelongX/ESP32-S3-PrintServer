> 这是旧版 PrintBridge 的历史资料。OnePrintHP 1.0.0 请使用[当前说明](../../README.md)与[串口助手](../../tools/setup.html)，不适用下文的旧密码、固件或分区操作。

# 内测历史资料，仅供开发者参考

# 把 HP LaserJet 1020 接到家里 Wi-Fi

适用开发板为 **ESP32-S3 N16R8**，带 16 MB Flash、8 MB 八线 PSRAM、独立 USB 转串口和原生 USB OTG。普通 ESP32、C3、S2、无 PSRAM 板和其他内存组合请勿直接刷。新版为试用版，请保留原有打印方式。

**V2.4.0 本地试用版**　新板请使用本版安装 ZIP。V2.3.x 请连接原热点，手动上传同一签名的 PrintBridge-v2.4.0.ota，无需整板擦除。下方固件羊代码对应历史版本。

### 新板快速入口

在电脑 Chrome 或 Edge 打开 [固件羊](https://easyhey.com/)，输入 6 位固件码。**仅用于可清空的新板**，首次烧录会擦除 Flash。旧板需要保留配网时请按[有线迁移教程](https://github.com/DWCD-Bingo/ESP32-PrintBridge/blob/main/docs/INSTALL.md)操作。

| 版本 | 固件羊 | 适合场景 | 下载 |
|---|---|---|---|
| V2.3.1 试用 | `3SAGRT` | 新装体验、签名 OTA、USB 重连 | [安装包](https://github.com/DWCD-Bingo/ESP32-PrintBridge/releases/download/v2.3.1/PrintBridge-v2.3.1.zip) · [发布说明](https://github.com/DWCD-Bingo/ESP32-PrintBridge/releases/tag/v2.3.1) |
| V2.2.1 试用 | `9EH9JZ` | 验证设备识别、导出诊断，无 OTA | [安装包](https://github.com/DWCD-Bingo/ESP32-PrintBridge/releases/download/v2.2.1/PrintBridge-v2.2.1.zip) · [发布说明](https://github.com/DWCD-Bingo/ESP32-PrintBridge/releases/tag/v2.2.1) |

安装助手在压缩包的 `tools/setup.html`。固件码仅用于选版本，V2.4.0 默认热点为 HP1020-Setup，热点密码和网页访问码均为 12345678。仅用于可信局域网，避免在公共环境部署。HP 打印机运行文件需由用户自行获取，详见教程。

## 先检查手里的设备

- HP LaserJet 1020 Plus 有 V2.1 实机记录。普通 1020 是候选机型，需要核对 03F0:2B17，欢迎反馈。HP 1018、1022 系列为实验性适配，未验证实际出纸。其他机型仅可尝试识别。
- 准备一根能传数据的 USB 线、一根与板子原生口匹配的 OTG 主机转接线、打印机原装 USB A 转 B 线、可靠的独立供电、A4 纸。
- 开发板的板载接口标注可能不同。请按板卡原理图确认哪个是 UART / COM，哪个是原生 USB / OTG，以及是否提供主机 VBUS。不要把两个电源并接或自行短接供电焊盘。
- 电脑装新版 Chrome 或 Edge。路由器开启 2.4 GHz WPA2 个人网络，密码 8 到 63 字节。设备间需要互通，关闭访客隔离。建议家庭 LAN 避开 192.168.4.0/24。
- 该项目使用普通 HTTP 和 IPP。系统打印不校验网页访问码，同一网络中的设备可发起打印。仅在可信网络中使用，请勿给 80、631 端口做公网转发。

## 1　电脑还联网时先下载文件

1. 解压本地 PrintBridge-v2.4.0.zip。公开版本也可从对应 GitHub Release 下载。请保留整个文件夹，里面有 tools/setup.html、安装脚本、分区文件、校验值和本文。用固件羊也需要准备安装助手。
2. 如需离线导入 1020 文件，请先[查阅 HP 插件说明](https://developers.hp.com/hp-linux-imaging-and-printing/binary_plugin.html)。确认自己的 HP 设备及使用方式符合许可后，自行从 [OpenPrinting 获取 hp_laserjet_1020.plugin](https://www.openprinting.org/download/printdriver/auxfiles/HP/plugins/hp_laserjet_1020.plugin)。保留原文件，不运行插件。已有相同的 hp_laserjet_1020.fw 可直接使用。
3. 开发板页面会在本地提取并校验文件，保存所选型号的运行数据。不同型号共用一个启动文件槽，切换后可能需要重新获取。该文件不会随本项目分发。请勿把插件或启动数据上传到 Issue。

## 2　选择一种有线安装方式

烧录时断开打印机，开发板 **UART / COM 口** 接电脑。烧录前确认选中的串口属于目标板。新板和旧板不要混用安装步骤。

### 新板在固件羊烧录

1. 打开 [固件羊](https://easyhey.com/)，输入与发布说明对应的 6 位固件码，核对 ESP32-S3、版本和 16 MB 容量。不使用固件码时可直接用下方本地方法。
2. 选择开发板的 USB 转串口。如果连接失败，按住 BOOT，短按 RST / EN，松开 BOOT，再连接。烧录过程中请勿断电。
3. 等待校验成功，关闭烧录标签页释放串口，短按 RST。首次启动可能需要几秒。此方式只用于可清空的新板，旧板数据可能丢失。
4. 如果用其他烧录工具，只有名称包含 factory 的合并镜像写在 **0x0**。不得把 images/app.bin 或 .ota 写在 0x0。

### 无需固件码的本地安装

建议用 Python 3.11 或 3.12。终端切换到解压后的安装包目录，串口号按实际替换。macOS 可运行 `ls /dev/cu.*` 比较插拔前后，Windows 在设备管理器查看 COM 口。

macOS / Linux

```bash
python3 -m venv .venv
.venv/bin/python -m pip install esptool==4.14.0
.venv/bin/python tools/install.py --mode new --port /dev/cu.usbserial-XXXX
```

Windows PowerShell

```powershell
py -m venv .venv
.\.venv\Scripts\python.exe -m pip install esptool==4.14.0
.\.venv\Scripts\python.exe tools\install.py --mode new --port COM5
```

脚本识别 S3 和 16 MB Flash，PSRAM 型号需要人工核对。**new 模式输入 ERASE 后会清空原程序和所有设置。** 若硬件启用了安全启动或 Flash 加密，停止使用这套脚本。传输不稳可追加 `--baud 115200`。

可选参数 `--driver hp1020` 会在擦除前征求许可、下载并校验启动文件。如果下载失败，按回车取消，或输入 SKIP 仅装基础固件。之后可在设备网页准备驱动。

### 已经在用本项目 V2.1 / V2.2

请下载目标版本安装包，使用前面的本地命令，把最后一行的 `--mode new` 改为 `--mode migrate`。首次启用 V2.3 OTA 必须使用 USB。无需先装 V2.2。

- 迁移会将完整 16 MB 备份保存到当前文件夹，检查现有项目名和分区表。看到 INSTALL 提示后再确认。备份含私密配置，只能自己保管。
- 旧版 NVS 地址 0x500000 不变，迁移脚本不写该区。会更新引导、分区表和应用，V2.3 还会初始化 OTA 选择区。切勿自行把填充后的合并镜像写在已配网的板子上。
- V2.1 原有的公共页面密码和热点会变更。用下一步读取新的信息，并导入一次启动文件。V2.2 迁移会保留独立启动文件区。旧版本板实机迁移仍待验证。
- 如需回到备份，在相同板子上关闭串口工具，用同一 Python 环境运行 `python -m esptool --chip esp32s3 --port 实际串口 write_flash 0x0 你的完整备份.bin`。整板会恢复至备份时状态，之后的设置会丢失。务必核对备份来源与大小。

## 3　读取本板密码，导入启动文件

1. 保持 UART 接电脑，双击安装包内的 **tools/setup.html**，用电脑 Chrome / Edge 打开。点「选择串口并读取」，选择刚才的 UART，短按一次 RST / EN，**不按 BOOT**。
2. V2.4.0 默认连接 HP1020-Setup，热点和网页使用相同的 8 位密码。旧版本升级前仍使用原来的热点和访问码。忘记时再次读取。如助手不可用，可用串口终端以 115200 波特率打开 UART，重启后查看 PRINTBRIDGE 行的三项值。不要公开串口日志。
3. 电脑 Wi-Fi 切换到该热点，选择「保持连接」。浏览器手动打开 [http://192.168.4.1/](http://192.168.4.1/)，输入**网页访问码**。
4. 在「下载打印机官方驱动」确认机型，选择对应的 .plugin 或 .fw，点「校验并保存官方驱动」。也可以先配网，再点击「下载官方驱动并启用」。页面显示已保存后即可。若提示文件不符，检查是否下载成网页或解压过的压缩包，请勿改名强行导入。

## 4　加入家里 Wi-Fi

在设备热点页面，展开「连接家里的 Wi-Fi」中的「选择或更换网络」。点「重扫」，选 2.4 GHz 网络，输入家庭 Wi-Fi 密码，点「保存并连接」。等待出现「已连接」及局域网 IP，再切回家里的 Wi-Fi。记录显示的实际地址，例如 http://192.168.1.80/。示例地址不能照抄。可在路由器为板子设置 DHCP 地址保留。

已连上家庭网络后可从局域网页面手动改配 Wi-Fi。若更换网络约 65 秒后仍无法取得 IP，设备会尝试恢复原网络。

## 5　接打印机

```text
独立电源 ── UART 供电口   ESP32-S3   原生 USB / OTG ── OTG 转接 ── 打印机 USB-B
手机、电脑 ── 家里 Wi-Fi ───┘                                     打印机独立供电
```

打印机装好纸、开机。首次加载运行文件约需 42 秒，另有主机启动与网络连接时间。浏览器访问刚才的局域网 IP，登录后等待「已就绪」。先点「预览测试页」，再点「打印当前页」，以实际出纸为准。若只有一个可用的原生 USB 口，需要先断开电脑再接打印机，板子重新上电后等待服务恢复。

## 6　手机与电脑原生打印

各客户端连接到同一可互通的局域网。优先选择 **A4、黑白、单面、1 份**。网页可选单份 PDF，留空打印全部，输入 1-3,5 打印指定页，或批量选择 JPEG、PNG。保持网页打开直至传输结束。停止按钮会阻止发送后续页面，已经提交的页面可能继续打印。系统队列接收 URF 或 PWG Raster，不接受直接上传原始 PDF 到 IPP。

| 客户端 | 操作 | 状态 |
|---|---|---|
| iPhone / iPad | 照片或文件 → 分享 → 打印 → 选择 HP LaserJet 1020 Plus → 打印 | iPhone 有 V2.1 实测，iPad 待测 |
| Android | 打开系统默认打印服务，照片 → 更多或分享 → 打印。找不到时检查默认打印服务或 Mopria 服务 | V2.1 有 Android 实测，各厂商菜单不同 |
| macOS | 系统设置 → 打印机与扫描仪 → 添加，优先选 Bonjour / AirPrint。手动添加选择 IPP，地址填板子 IP，队列填 /ipp/print | V2.1 有实测 |
| Windows | 设置 → 蓝牙和设备 → 打印机和扫描仪 → 添加设备。若系统提供 IPP 手动添加，填 http://板子IP:631/ipp/print，优先使用 Microsoft IPP Class Driver | 暂无实机验证，失败时使用网页 |

## 常见问题

| 现象 | 检查顺序 |
|---|---|
| 电源灯亮，没有热点 | 确认 N16R8、数据线和独立供电。拔掉打印机短按 RST，在 UART 查启动情况。V2.4.0 默认热点名为 HP1020-Setup |
| 192.168.4.1 打不开 | 选择保持连接，确认仍连板子热点，暂时关闭自动切换网络或代理，输入完整 http 地址。家里 Wi-Fi 下要用局域网地址 |
| 原来的 IP 失效 | 从路由器或热点状态页重新读取 IP，核对新的打印队列地址。没有固定的出厂局域网 IP |
| 网页打开却搜不到打印机 | 先看设备是否就绪。仅就绪后广播，确认同网、允许设备间通信及 mDNS，删除旧的失效队列后重试 |
| 无 USB 标识 | 检查原生 USB 口、OTG 主机转接、VBUS、打印机独立供电和数据线。UART 口不能控制打印机 |
| 识别出型号但无法打印 | 核对 VID:PID、启动文件、FWVER 状态。其他型号可下载诊断 JSON 发起适配申请 |
| 传输完成但未出纸 | 查看缺纸、卡纸、硒鼓和指示灯。USB 发送成功无法证明纸张已输出 |
| 需要更多帮助 | 展开「设备识别与启动诊断」，导出 JSON，检查脱敏后在仓库开 Issue。不要贴完整截图、原始文档或备份 |

