# Brother MFC-7360 / MFC-7360N 适配

## 当前状态

这是 **实验性打印及网页扫描固件**，已在本机和 QEMU 验证打印和网页扫描链路，尚未用这两款真机验收。

| 功能 | 实现 | 还需验证 |
|---|---|---|
| TCP 9100 | 将原厂驱动生成的打印数据按原字节发送到 USB Printer Class Bulk OUT；不回传状态 | Windows 原厂驱动配 RAW 端口后实际出纸 |
| AirPrint / IPP | `image/urf` 或 `image/pwg-raster` → 流式 Brother HBP（PJL/PCL mode 1030）；A4/Letter、单面黑白、输入 300/600 dpi（统一输出 600 dpi） | 真机 USB 接收、纸面位置、多页换页和 iPhone Bonjour 发现 |
| 网页扫描 | [独立 Brother 扫描后端](brother-web-scan.md)，平板彩色 JPEG；不广播 AirScan | 真机平板进纸区域、USB 会话、取消后重试 |

## 开源与机型依据

- 固件在 [ngxson/esp32-usb-to-airprint](https://github.com/ngxson/esp32-usb-to-airprint) 的 IPP、DNS-SD、USB Host 基础上开发。Brother 的编码参照 [brlaser](https://github.com/Owl-Maintain/brlaser/tree/edf2770c4573973d5b90ce57ec407e675348c196) 中的 MFC-7360N 打印配置（`PJL,HBP`，默认 600 dpi）与解码器；固件未引入 brlaser 源文件或运行时依赖。
- Brother 官方 [brscan4 0.4.11-1 Linux 软件包](https://download.brother.com/welcome/dlf105200/brscan4-0.4.11-1.amd64.deb) 的 `Brsane4.ini` 明列 `04f9:024d`（MFC-7360）与 `04f9:0270`（MFC-7360N），两行扫描配置参数一致。固件可按 USB ID 匹配，也支持用 IEEE 1284 Device ID 的型号识别；如果没有这一字段，可用 Brother USB Vendor ID 加产品字符串识别。
- [dmikushin/brscan](https://github.com/dmikushin/brscan/tree/8e0cd8f003f70e4437ca74d387fe358492157ae4) 可作为扫描实现的参考，但该仓库给出的 USB 实现示例是 DCP-1510，不能因此假定它的端点、初始化和能力对 MFC-7360 有效。已有 `mfc7360-console` 可继续使用 Linux/SANE `brother4` 扫描；本工程不改动或部署该服务。

## 软件验证

- 用 `make -C host brother_host` 构建并创建 `host/out` 目录，再运行 `host/brother_host host/out` 和 `python tools/check_brother_print.py host/out`。生成的 A4 600 dpi 双页、Letter 300 dpi 和 A4 300 dpi 空白页逐行解码核对；非空样张也用 brlaser 的 `brdecode` 独立解码，与预期位图逐字节一致。
- Windows 可运行 `tools/build-n16r8.ps1 -Qemu -Brother`，再用 `python tools/qemu_bridge_smoke.py <qemu-system-xtensa> --build build-qemu-brother --expected-brother-prn host/out/brother-blank-300.prn`。测试合成 AirPrint 作业的 HBP 字节数和 CRC、IPP 黑白能力、9100 字节透明传输、USB 作业互斥，Brother 网页 JPEG，以及 eSCL 不发布。仿真不模拟实物打印机和 iPhone。

## 真机验收与扫描资料

1. 确认板型、电源和备份后，通过板子的串口烧录 `build/` 实机版，不要刷 QEMU 构建。按[手机热点配网](../README.zh-CN.md#手机热点配网)连接 2.4 GHz Wi-Fi，无须在 `.env` 写入密码。打印机接原生 USB OTG Host 口，按板卡规格提供 5 V VBUS。
2. 查看串口是否识别为 `brother-mfc7360`。在 Windows 用 Brother 对应型号的原厂驱动，添加以 ESP32 IP 为地址的标准 TCP/IP 端口，选择 RAW、9100，关闭 SNMP 状态查询。放入 A4 纸，打一页无隐私内容的测试页，不要直接把 PDF 文件推给 9100。
3. 用同一局域网的 iPhone 在系统打印面板选择 ESP32 发布的打印机，打一页 A4，再验两页顺序、黑白输出和页边距。如果现有主机也广播该打印机，请在面板中确认选中的是 ESP32 队列。
4. 扫描阶段先收集 ESP32 串口的 `interface` / `endpoint` 枚举日志，或 Linux 上的 `lsusb -v -d 04f9:024d`（7360N 改为 `04f9:0270`）和 `scanimage -L` 输出；分享前遮去序列号。只有确认后才在 Linux 用空白测试纸采集一次 `brother4` 正常平板扫描的 USB 控制/数据流程，不采集日常文档。
