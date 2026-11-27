# ESP32-S3-N16R8 局域网打印 / 扫描桥

基于 [ngxson/esp32-usb-to-airprint](https://github.com/ngxson/esp32-usb-to-airprint)（MIT），上游提交见 `UPSTREAM_REVISION`。保留 AirPrint、AirScan 和网页界面，新增 TCP 9100。独立目录，不改动现有 `mfc7360-console`。

| 功能 | 客户端配置 | 对 USB 打印机的要求 |
|---|---|---|
| RAW / JetDirect | Windows：添加标准 TCP/IP 端口（填 ESP32 的 IP）、协议 RAW、端口 9100、关闭 SNMP 状态查询，选择打印机对应驱动 | USB 打印机类 7/1/1 或 7/1/2；发送的是驱动生成的打印机数据，不是 PDF 或普通文档。只做单向输出，不转发打印机状态或响应 |
| AirPrint / IPP | iPhone、iPad、Mac 在同一局域网选择 `ESP32 Print Bridge` | 固件需要识别机型且有对应的打印编码器；机型见 [兼容表](README.md#supported-printers)，不是所有 USB 打印机 |
| AirScan / eSCL、网页扫描 | 在 Mac「图像捕捉」内选择扫描仪，或打开 `http://esp32-print-bridge.local/`（也可用 ESP32 的 IP） | 还需要可用的扫描协议驱动及 USB 扫描接口；Canon 可用网页和 AirScan；指定的 Brother 型号可用网页。均为平板 JPEG，不支持自动进纸器 |

未知机型不发布 AirPrint/AirScan，也不会通过 IPP 或板载测试页发送 Canon 数据。若其 USB 打印接口兼容，仍可尝试由原厂驱动生成数据后通过 9100 打印。上游实机验证的是 Canon MG2550S；表中其他机型的标记不等于已经在本板验证。

## 当前状态与已知问题

- **实机**：MFC-7360 的 A4 / 150 dpi 平板流式扫描在 `0.3.18-brother-tail` 实机测通；`0.3.19-zh-ui` 实机记录到一次 iPhone AirPrint 作业成功完成一页。此前一次提交提示「打印机不再可用」，未确认原因。300/600 dpi 扫描、Windows 9100 实际出纸仍需独立验收。
- **待验证**：MFC-7470D 已通过仿真，尚待实机打印与扫描验收。MG2580S 直连电脑可扫描，但 ESP32 当前实测在扫描初始化 `StartJob` 阶段失败。Brother 仅提供网页扫描，不发布 AirScan。
- **源码与实机版本**：`0.3.20-workbench` 包含图片导入和下列工作台修复。已通过签名 OTA 在连接 MFC-7360 的 ESP32 上启动并确认；工作台资源与本地构建一致，未在此次更新中发起实机打印或扫描。浏览器仍需能解码所选文件；不支持 HEIC/HEIF 时可先转换成 JPG 或 PNG。
- **工作台修复**：文件库写不进去时仍可从「上传并打印」直接预览、提交，同时提示文件未保存。打印结果按作业状态显示；文档处理源页缺失时会提示第几页并阻止导出，避免漏页。实时状态连接失败时，前台页面定时获取状态，推送恢复后自动停止轮询。取消扫描会区分请求已收到和未获确认，最终结果以扫描状态为准。

## 联网后的工作台

从 `0.3.9-workbench` 起，在同一局域网用手机或电脑打开打印桥 IP 即可看到工作台。先看「打印桥」是否在线，再看驱动和扫描接口；接口已识别不代表已成功扫图。首页的「文件打印」「网页扫描」只打开设置，不会立即出纸或启动扫描。「本地文件」和「文档处理」使用当前浏览器的存储。手机子页左上角可返回工作台。

### USB 诊断（从 `0.3.10-usb-diag` 起）

在同一可信局域网打开 **工作台 → USB 诊断**，或直接打开 `http://打印桥IP/usb-diagnostics.html`。这是独立的只读页，不会跟随下载扫描件，不需要连接电脑或开启调试模式。`GET /api/usb-diagnostics` 提供相同记录，不支持写入。页面可见时每 3 秒刷新一次，读取失败保留历史并把当前状态标为待确认。

先看「发现 USB 设备」和 `VID:PID`，再看打印/扫描接口接管、匹配到的驱动。已枚举但无内置驱动不等于没插线；没有新记录也不能断言转接头无供电。若出现扫描失败，可查看错误、阶段及端点（固件取得时）。只记录最近 32 条，显示本次开机后的时间；页未打开也记录，重启清空。不会输出设备序列号、原始串口日志、Wi-Fi 凭据、文件名或文档内容。不提供远程解锁、重启或烧写操作。

从 `0.3.11-brother-scan` 起，工作台打开 USB 诊断时会另开标签页，不会替换正在接收扫描件的页面。流式扫描完成前不要关闭原标签页。Brother 驱动在打开会话后先发送参数查询，再读取应答；失败时会记录首次失败的阶段（打开会话、查询扫描参数、启动扫描、读取图像或关闭会话），不会被后续清理操作覆盖。

从 `0.3.12-brother-diag` 起，如果 Brother 在「读取图像」阶段报告协议错误，请在重启前查看同一时刻的 **Brother 读图** 事件。它给出第一个不合规则的记录：原因、已完成的设备行数，以及可用的记录头和声明长度。例如「行宽」按点计算，「报文长度」按字节计算。排查只需这条事件和扫描失败事件，不必发送扫描件。旧固件的失败无法追溯补录。

## 这三个机型的支持状态

同一个固件自动识别，USB OTG **一次接一台**，换机不用换固件。下表是已实现并经软件验证的功能，不代表已经在这些实机上出纸或扫图。

| 机型 | TCP 9100（Windows） | AirPrint / IPP | 网页扫描 / eSCL |
|---|---|---|---|
| Canon PIXMA MG2580S | 用该型号原厂驱动；需真机确认 USB 有 7/1/1 或 7/1/2，仅有 7/1/3 时不支持 RAW | 按 MG2500 系列驱动，彩色、单面，A4/Letter、300/600 dpi | 已接入 Canon 平板彩色 JPEG；需要 USB 扫描接口，待真机测通 |
| Brother MFC-7470D | 用该型号原厂驱动或 BR-Script 驱动；待真机验收 | 独立 BR-Script3/PostScript 驱动，黑白、单面，A4/Letter、300/600 dpi；本固件暂不支持双面 | 已接入平板网页扫描，待真机测试；不发布 AirScan |
| Brother MFC-7360 / 7360N | 用该型号原厂驱动；待真机验收 | [HBP 驱动](docs/brother-mfc7360.md)，黑白、单面，A4/Letter、300/600 dpi；7360 已有一次 iPhone 作业成功记录，7360N 待验收 | 7360 实测通过 A4 / 150 dpi 平板流式扫描，7360N 待验收；不发布 AirScan |

MG2580S 与 MG2500 系列的对应关系见 [佳能操作指南](https://www.canon.com.cn/supports/download/simsdetail/MT00000152.html)；MFC-7470D 的 BR-Script3 见 [Brother 规格](https://support.brother.com/g/b/spec.aspx?c=as_ot&lang=en&prod=mfc7470d_as_cn)。Brother 使用同一个 USB 扫描后端，详见 [Brother 网页扫描与真机验收](docs/brother-web-scan.md)。打开设备网页后点 「网页扫描」，首次建议使用玻璃板、A4、150 dpi；预览和成功保存不需要电脑运行驱动。

### MG2580S 扫描停在 0 行时

从 `0.3.7-scan-recovery` 起，网页 「网页扫描」 在扫描或失败时会显示阶段和最近的 USB 端点；`/scan/status` 也能读取 `phase`、`usb_ep`（十进制）和 `reconnect_usb`。例如 `StartJob`、`0x88` 表示最后记录在启动作业阶段的输入端点，并不等于已读到图像。

若页面明确提示重接 USB，请保持打印机和 ESP32 通电，只拔插**打印机的数据线**。此状态下固件会拒绝新打印、扫描任务，避免重发可能已被打印机执行的命令。重新识别后再试；不需要清除 Wi-Fi 配网。测试版仍待 MG2580S 实机验证。

## 手机热点配网

1. 首次开机没有已保存的 Wi-Fi 时，板子会开启 `ESPPrint-Setup-XXXXXX` 热点。热点初始 WPA2 密码为 **`12345678`**，不需要查看串口。这不是家里的 Wi-Fi 密码。
2. 手机连接这个热点。如果系统提示「无互联网」，选择保持连接。用浏览器手动打开 **`http://192.168.4.1/`**（不是 HTTPS），等待打印桥搜索附近的 **2.4 GHz** Wi-Fi，在列表中点选网络，再输入密码（开放网络留空）。网络按信号排序，同名网络只显示一次。找不到时点「重新搜索」，或点「手动添加 / 隐藏网络」自行输入。设备测试连接并拿到 DHCP 地址后才保存；失败可重试，不覆盖之前的配置。
3. 成功后页面会短暂显示局域网 IP，随后配网热点关闭。手机切回家里的 Wi-Fi，再用板子的 IP 或 `esp32-print-bridge.local` 访问打印和管理服务。下次开机自动连接，不需要再配网。

要换 Wi-Fi：板子已启动且空闲时（如果 OLED 已休眠，先按一下唤醒），长按 **BOOT 约 6 秒后松开**，板子会重启并开启配网热点。旧配置不会被长按清除；如果未成功提交新配置，普通重启仍会尝试旧网络。若开机时旧网络约 30 秒没有连接成功，板子也会自动开启配网热点。可选 OLED 会显示配网页地址。

**修改热点密码**：连接配网热点后，在配网页底部点「热点管理 · 修改热点密码」（`http://192.168.4.1/manage`）。输入当前热点密码和两遍新密码（8–63 个可打印 ASCII 字符），保存到 NVS。下次开启热点时使用新密码；本次连接和已保存的路由器配置不变。如果手机记住了旧密码，忘记该热点后用新密码连接。管理入口只在配网热点开启时可用，建议首次配网就改掉公开的初始密码。

配网页只在设置热点使用，通过 WPA2 保护无线链路，不使用 HTTPS。家用 Wi-Fi 凭据保存在板子 NVS，默认没有开启闪存加密；应避免把带有个人设置的整片闪存备份公开。配网时不开放 TCP 9100、AirPrint、eSCL 或调试/OTA 服务。

## 板载状态灯

GPIO48 上的**一颗 RGB 灯**用颜色和节奏区分状态，独立的电源红灯不变。

| RGB 灯 | 工作状态 |
|---|---|
| 蓝色慢闪 | 正在连接 Wi‑Fi，或网络服务尚未就绪 |
| 蓝色常亮 | 配网热点已开启 |
| 黄色常亮 | 已联网，未检测到 USB 打印机 |
| 绿色常亮 | 已联网，USB 打印机就绪 |
| 绿色闪烁 | 正在打印（9100、AirPrint 或本地测试页） |
| 青色闪烁 | 正在扫描（网页、eSCL 或按钮） |
| 红色快闪 | 刚刚作业失败或更新失败，约 3 秒后恢复 |
| 紫色慢闪 | OTA 已解锁，等待上传 |
| 紫色快闪 | 正在处理 OTA、等待重启或确认新固件，勿断电 |
| 白色短闪 | 空闲时收到 AirPrint 的「识别打印机」请求 |

## 网页固件更新（OTA）

**免串口签名升级（从 `0.3.13-ota-base` 起）**：在 `/update` 选择本设备信任的更高版本 `.espota` 包即可，无需 BOOT 或串口。也可直接请求接口，HTTP 请求体是文件本身，不是表单、JSON 或 Base64：

```powershell
$bridge = 'http://esp32-print-bridge.local' # 也可换成本机设备的局域网 IP
curl.exe --fail-with-body -H "Content-Type: application/octet-stream" --data-binary "@next.espota" "$bridge/update/signed"
curl.exe "$bridge/update/status"
```

`202` 只表示设备验签、写入备用分区并接受重启。状态接口以纯文本返回四行：版本、分区、启动确认状态、裸镜像锁状态。确认**目标版本 + 分区已切换 + `valid`**才算完成；`locked` 不妨碍使用签名包。`403` 表示签名、版本或包头不符，`409` 表示忙或当前版本未确认。不要自动重发上传。`python tools/signed_ota.py 主机名或IP next.espota` 可上传一次并等候确认。

维护者先递增版本号的前三个数字（仅改后缀不算新版本），构建实机应用，在首次配置签名的 Windows 用户下执行 `tools/sign_ota.ps1 -Image <应用.bin> -Out <新文件.espota>`。P-256 私钥保存在当前 Windows 用户的不可导出 CNG 密钥容器，固件只嵌入公钥；不能用另一台电脑自建同名密钥替代。签名包可以复制到其他电脑或手机上传。丢失签名环境需通过本机物理维护途径重新配置信任公钥。此模式验证固件发布者，不验证上传者身份，持有新包且能访问局域网的人可以触发该次更新。不要映射公网端口。

**旧版 / 裸 `.bin` 维护流程（保留）**：首次启用需要从串口装入支持网页 OTA 的版本；本项目已配网的设备请保留 NVS，不要整片擦除。之后在可信局域网打开设备首页的「固件更新」（`/update`）。

1. 等打印或扫描结束，打开板子的 UART 日志（115200）。如果 OLED 已休眠，先按一下唤醒。
2. 空闲时长按 **BOOT 约 3–5 秒后松开**，RGB 灯变成紫色慢闪。从串口拿到 8 位一次性验证码，2 分钟内有效；达到 5 次失败需重新解锁。按住 6 秒或更久松开是进入 Wi‑Fi 配网，不是 OTA。
3. 选择实机版 **`build/usb_host_probe.bin`**，填写验证码并确认更新。不要选择合并镜像或 QEMU 版。上传、重启和确认期间请勿断电。

新应用写入备用 OTA 分区，校验通过才切换；不会覆盖 NVS 的 Wi‑Fi 或热点密码。新版本的 Wi‑Fi、网页和打印服务正常约 20 秒后确认；180 秒内未确认则尝试回滚。上传失败留在原版本。正常模式不需要开启旧调试服务。网页走 HTTP，未提供 HTTPS；裸 `.bin` 依赖物理授权而非签名；不要把它暴露到公网。

## 构建与接线

1. 首次构建会生成可选的 `.env`，用于主机名、打印机名称、`MODE` 等。**Wi-Fi 字段可留空**，用上面的手机配网流程，不必重编译。旧版 `.env` 中写入固件的 Wi-Fi 配置仍可作为备用初始值，但板上已保存的值优先。`RAW9100=0` 可关闭 9100。
2. Windows，在项目目录运行 `powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\build-n16r8.ps1`。脚本使用已经激活的 ESP-IDF，或使用本工作区的 `source-build-env.ps1`。产物及完整偏移参数在 `build/usb_host_probe.bin`、`build/flash_args`。也可沿用上游 PlatformIO 构建流程。
3. 烧录通过板子的串口（COM/UART）。打印机通过数据线或适合板型的 Host 转接头接板子的原生 USB OTG 口。确认 OTG 的 5 V VBUS 供电接法，按板子的原理图操作，不要盲目短接。务必在确定板卡、串口和现有固件的备份需求后再刷写。`build/esp32-print-bridge-n16r8.bin` 是从 0 地址写入的合并镜像，会覆盖 NVS 区域；已配网的设备要保留设置，应使用不擦除 NVS 的分段更新方式。
4. 9100 与 AirPrint、网页和 eSCL 服务没有面向陌生客户端的访问控制，只在可信局域网使用，不要从公网转发端口。打印与扫描共用一个 USB 作业锁，不能同时运行。RAW 每连接一个作业，以 TCP EOF 为结束；等待数据最多约 30 秒，USB 持续阻塞约 45 秒时终止。已发送的部分无法撤回。

## 验证

- 实机版生成到 `build/`，QEMU 版生成到 `build-qemu/`、`build-qemu-brother/`、`build-qemu-brother-7470d/` 或 `build-qemu-provisioning/`。不能把 QEMU 版刷到板上。
- 本地快速仿真：用 `tools/build-n16r8.ps1 -Qemu` 构建，再执行 `python tools/qemu_bridge_smoke.py <qemu-system-xtensa 路径> --check-timeout`。覆盖 RAW 二进制校验、空连不锁设备、作业互斥、IPP/URF 打印、eSCL JPEG 扫描，以及 RAW 空闲超时恢复。仿真使用假打印机/扫描仪，不验证 USB、电气接线、Bonjour 发现或实际出纸。
- OTA 仿真：用普通 QEMU 版加 `--ota build/usb_host_probe.bin`；验证错误授权、实机版隔离、作业互斥、短传与损坏拒绝、分区切换和回滚。实机镜像只用作不匹配的测试样本。
- 配网仿真：用 `tools/build-n16r8.ps1 -Qemu -Provisioning` 构建，运行 `python tools/qemu_bridge_smoke.py <qemu-system-xtensa 路径> --build build-qemu-provisioning --provisioning`。用模拟 MG2580S 和 STA 测试表单、热点改密、失败重试、NVS 保存/读取及配网结束后的打印服务切换；Wi-Fi 射频、DHCP 接入真实路由器和手机行为需要真机测试。
- MFC-7470D 仿真：用 `tools/build-n16r8.ps1 -Qemu -Brother7470D` 构建，通过主机测试生成 `host/out/brother-7470d-blank-300.prn`，再运行 `python tools/qemu_bridge_smoke.py <qemu-system-xtensa 路径> --build build-qemu-brother-7470d --expected-7470d-prn host/out/brother-7470d-blank-300.prn`。主机测试覆盖尺寸、单双页、图像内容和输出失败；仿真覆盖黑白 IPP、PostScript 输出、网页扫描 JPEG（保留和流式）、打印与扫描互斥；Brother 不发布 eSCL。
- 上板验收：用原厂驱动从 Windows 走 RAW 打一页、再在 iPhone 的系统打印面板用 AirPrint 打一页。只有固件支持扫描的机型，才在「图像捕捉」或网页扫一张空白测试纸。
