# Harness 覆盖边界：离线能证明什么，不能证明什么

## 结论

> **开发验证 harness 较完善；协议回归较完善；真实打印机/驱动兼容验收仍未完成。**

离线 harness 能证明“协议格式和状态机符合预期”，不能证明“真实打印机在真实 Windows 驱动下一定工作”。

## 覆盖矩阵

| 方向 | 完善度 | 证据 |
|---|---:|---|
| GDI/ZjStream 结构 | 8/10 | `tools/gdi_zjstream_harness.py`、`test_gdi_zjstream_harness.py` |
| USB/IP 协议 | 8/10 | `tools/usbip_airusb_harness.py`（DEVLIST/IMPORT/描述符/控制传输/mDNS） |
| 固件 host 测试 | 8/10 | `tools/run_tests.sh`（C：USB/IP、打印、扫描、IPP） |
| QEMU 运行验证 | 7/10 | `tools/qemu_selftest.sh`（IPP、扫描、OTA、崩溃、云目录/诊断） |
| 云 OTA / 云诊断 | 7/10 | QEMU 模拟链路；公网 CDN 未闭环 |
| Windows 原厂驱动 | 3/10 | 必须真实 Windows + 厂商驱动 |
| 真机打印/扫描验收 | 3/10 | 主要 Brother 实测，其他为模拟 |

## 离线 harness 能证明

- ZjStream 记录结构、PJL、页面字段、JBIG BIH/BID 参数正确；
- 损坏的原始数据被拒绝，不会挂起或输出白纸（`test_gdi_zjstream_corrupt.py`）；
- USB/IP 的 DEVLIST/IMPORT、描述符、控制传输、PJ 请求、mDNS 发现；
- IPP/URF/PWG、网页打印、扫描、OTA、云目录/诊断的模拟回归；
- 代码层没有 harness 自身失败。

## 离线 harness 不能证明

- Windows `usbip-win2` + UDE 是否把设备枚举成正确硬件 ID；
- 原厂打印驱动是否绑定、打印队列是否出现；
- WIA/TWAIN 是否能 `Transfer`（Brother 仍失败）；
- Canon MG2580S 是否触发 `0x50` 蓝屏；
- 真实出纸、墨量、纸张尺寸；
- USB/IP 长时间打印/扫描稳定性；
- 云 OTA 经公网 CDN 的真实链路。

## 四个优先缺口

| 缺口 | 工具 | 状态 |
|---|---|---|
| USB/IP 长会话 + 本地打印/扫描排队交接 | `host/usb_share_host` + 真机记录（2026-12-11，Brother 出纸确认） | 本地交接已验证；主机侧打印未验证 |
| Windows 驱动黑盒验收 | `tools/collect-windows-acceptance.ps1` | 已提供 |
| GDI 原始数据损坏回归 | `tools/test_gdi_zjstream_corrupt.py` | 已提供（10 项） |
| 公网 CDN 云 OTA | `docs/aliyun-cdn-setup.md` + `OTA_HOST` | 待配 CDN |

## Windows 黑盒采集

```powershell
pwsh tools/collect-windows-acceptance.ps1 -Print -OutFile .\acceptance.json
```

采集：

- `usbip port`、USB 设备 Hardware ID、PnP 状态；
- 打印队列、Spooler；
- WIA 设备与 `Transfer` 结果（HRESULT/字节数/耗时）；
- 测试页提交与任务状态；
- 最近 bugcheck（用于确认没有触发蓝屏）。

## N16R8

### 云端设备身份不可变规则

`tools/n16r8_harness.py` 和 `tools/test_n16r8_harness.py` 固定检查以下规则：

- 同一 eFuse MAC 的 `deviceRef` 和 P-256 签名密钥在普通刷机、OTA、重启和可恢复故障恢复后保持不变；
- 可恢复恢复流程不能对云端 NVS 执行整体擦除，必须保留 `sign_p256`、`sign_bound`、登记凭据和云端权限；
- 签名密钥的 owner 使用 eFuse MAC 计算，不能依赖可轮换的 bearer；
- 旧版本中用 bearer 作为 owner 的密钥只迁移 owner 标记，保留原私钥，禁止静默生成新钥匙；
- 完整出厂重置仍然可以清除全部 NVS，此操作之后必须重新登记设备，不能伪装成普通升级。

这条规则用于防止第二次刷机后同一台设备出现 `409 Conflict`。`409` 的根因是设备公钥发生变化，而不是“一机一码”重复。

### 离线检查

```powershell
python tools/test_n16r8_harness.py
pwsh tools/preflight.ps1
python tools/n16r8_harness.py --build build --variant normal
python tools/n16r8_harness.py --build build-usbip --variant usbip
```

这些命令不连接开发板。预检会分别签名、验签两个临时包，只清理本次创建的临时文件。验证待发布文件时，在普通版命令后加 `--package 路径.espota --full 路径.bin`，两者可以单独使用。必须保留生成这些文件的同一次构建，重新构建后即使版本号相同也可能产生不同字节。全量检查使用解压后的 16 MiB 合并镜像。

- ESP32-S3-N16R8 使用 16 MiB Flash 和 8 MiB 八线 PSRAM。检查实际烧录参数 DIO、80 MHz、16 MB，以及 PSRAM 八线模式、80 MHz、外部栈、TLS 外部内存和 OTA 回滚。容量和供电仍需上板确认。
- 这块板的默认接线为 RGB GPIO48、BOOT GPIO0、按键 GPIO4/5、OLED SDA/SCL GPIO42/41。外设不能冲突，也不能占用原生 USB D−/D+ GPIO19/20 或 Flash、八线 PSRAM 保留引脚。使用原生 USB Host 和带数据线的 OTG 转接头，确认主机端有 5 V VBUS。串口可用无法证明 Host 口已供电。不要让开发电脑切换到配网热点，改用手机测试。
- 引导程序从 `0x0` 开始，分区表在 `0x8000`，初始 OTA 数据在 `0xf000`。两个 4 MiB 应用槽分别从 `0x20000` 和 `0x420000` 开始，512 KiB 的 `prn_fw` 从 `0x840000` 开始。逐项检查分区表、镜像摘要、版本、签名载荷和空白间隙。普通版禁止混入 USB/IP 专版、虚拟导入、诊断和模拟器配置。OTA 不能替换分区表。
- USB 打印 OUT DMA 合计最多 8 KiB。扫描栈至少 20 KiB，有 PSRAM 时放入外存，创建后恢复调用者配置。用 151 曾出现的最大内部连续块 19456 字节模拟碎片场景。这个数字只用于回归。HTTP 连接栈至少 16 KiB，PDF 栈至少 64 KiB，均使用 PSRAM。事件线程内部栈最多 12 KiB，保留至少 768 KiB PSRAM。默认 8192 字节的内部优先分配阈值不能保证栈位置。NVS、OTA 和云端写入路径显式使用内部栈。
- 7470D 的主机样例覆盖 A4 和 Letter、300 和 600 dpi、灰度和 RGB、同单横向转竖向。检查纸型、旋转矩阵、逐像素四角和作业收尾。Windows 专用 QEMU 测试经 IPP 提交 7015×4960 的横向 URF，核对模拟 USB 输出长度和 CRC，再检查六单历史及网页扫描的正常、错误和超时路径。

### 默认打印质量

- 在工作台「设备设置 → 默认打印质量」切换 600 或 300 dpi。出厂及恢复出厂后为 600 dpi。只对新作业生效，设备保存到 NVS。单次手选和打印预设优先，驱动仅支持一档时按可用能力回退。RAW 9100 和云端转换沿用各自驱动。
- 管理接口 `/api/settings/print` 使用与其他设置相同的管理员、Host 和 CSRF 检查。GET 返回 `token` 和 `defaultDpi`，POST 使用 `application/x-espprint-settings`，字段为 `token` 与 `dpi`。不允许自动重放写请求。
- 在 `web` 目录运行 `npm run build` 和 `node tests/workbench.mjs --print-quality` 可验证手机与桌面布局、刷新、单次覆盖和实际发出的 URF 分辨率。浏览器测试使用模拟设备。
- 7470D 的 QEMU 测试核对 IPP 默认值、网页队列、无效设置拒绝、300 dpi 作业、600 dpi 横向作业及重启后保留 300 dpi。模拟闪存仅在初次启动执行恢复出厂自测，避免每次开机清除设置。手机可自行选择分辨率，真机验收时检查作业诊断中的 `dpi`。

### 单独验收真机

```powershell
python tools/hardware_smoke.py --host 192.168.3.151 --version 0.5.5 --model "Brother MFC-7470D" --job 1
```

按实际目标替换地址、预期版本和型号。默认只读设备版本、USB 驱动、状态快照、SSE 和扫描状态。`--job` 可省略，只显示指定作业的诊断元数据。多页作业的宽、高和 dpi 表示最近处理的页面。可加 `--boot-log 串口日志路径` 检查启动内存，缺少日志时记录未验证，避免为了取日志重启设备。

单独获准执行扫描后，确认玻璃板可用并加 `--scan`。该选项仅用于空闲的 USB 7470D，有已保存的图片就停止。先验证 150 dpi A4 保存和按编号取图，再执行卡片流式扫描，检查 JPEG 首尾、尺寸、行数及缓存释放。扫描内容不落盘。测试期间避免其他客户端抢占设备。

真机打印需用手机重发有问题的页面并核对纸面两侧、朝向和下一页。桥接完成只说明数据处理和发送结束。USB/IP 另做真实客户端挂载和释放，其他型号按对应驱动核验实物。刷机、重启和发布需单独授权。在 WORKTREE.md 记录设备、版本、包、证据和未验收项目。

### 工作台加载与内存回归

离线检查使用本机回环 HTTP 服务和合成数据，无需接板。已有的 `preflight.ps1` 和 `run_tests.sh` 会通过 `test_n16r8_harness.py` 执行，也可以单独运行。

```powershell
python tools/test_n16r8_harness.py WorkbenchTests -v
```

离线用例要求两个资源下载实际重叠，检查 HTTP 200 后正文停滞、脚本截断、样式内容错误、状态 JSON 长度不符、SSE 断开、运行时间回退和设置任务失败计数增加。

真机验收使用与设备固件同一次构建的 `web/dist`。把示例地址、版本和 USB 型号替换为实际值。此模式只发送 GET 请求，不能与 `--scan` 同用。

```powershell
python tools/hardware_smoke.py --host 192.168.1.38 --version 0.5.12 --model "HP DeskJet 2700 series" --workbench
```

完成基本设备核对后，保持一条 SSE 连接，连续三轮下载首页、并发下载首页引用的 JS 和 CSS，校验 gzip、长度和解压后的完整内容。每轮读取设备状态和健康信息，最后检查同一条 SSE 连接的后续状态或心跳。单个资源限时 4 秒，空闲设备的心跳间隔为 15 秒，等待超时为 20 秒。若提示内容不匹配，先核对本地构建版本。

输出包含下载大小和耗时、设备运行时间、内部可用内存、最大连续块、开机以来的最低可用内存及剩余 PSRAM，内存单位为字节。最低值可能来自本轮之前的活动，仅供排查。本检查不验证浏览器渲染、实际出纸或扫描质量。

## preflight 的边界

`tools/preflight.ps1` 默认包含上述硬件检查、主机样例、USB/IP、两种固件构建、托盘、Web 单测、类型检查和临时包验签。有可用的 QEMU 时还会执行模拟测试。

完整套件需要：

```powershell
pwsh tools/preflight.ps1 -HostFull -QemuFull -E2e
```

Windows 上没有 bash/make 时，`-HostFull`/`QemuFull` 会被跳过，必须在发布记录里写“未运行”，不能把默认 preflight 当成完整验收。

## 判定原则

1. 设备管理器能枚举 ≠ 可用；
2. `usbip attach` 返回 0 ≠ 驱动可用；
3. harness PASS ≠ 真实打印机兼容；
4. 只有“真实出纸/真实 WIA 取图”才算真机验收。

## USB/IP 与本地打印/扫描的交接

状态机层面已有覆盖：`host/usb_share_host` 用 fake USB 验证了
FIFO handoff、延迟 DMA、超时恢复、失败释放、重新枚举、detach 和取消。

QEMU 无法覆盖的部分：QEMU 没有 OTG 控制器，USB/IP 的“真实 USB 设备 + 传输”
只能上真机。真机验收步骤见 `docs/usbip-handback-acceptance.md`。

## 0.4.0 新增的 harness 覆盖（2026-12-11）

- **云端控制服务**：`server/oneprint-control/harness.test.js`（随 `tools/run_tests.sh`
  的 `node --test` 一起跑）：
  - `validReport` 接受 `result.state=downloaded`，拒绝未知状态与非法任务 ID；
  - `firmware_delete`：删除成功 200、重复删除 404、非法 SHA 400；
  - 设备删除：同时清理任务、诊断、待确认记录；
  - HP 固件列表与按 SHA 下载（`HP_FIRMWARE_DIRS` 指向临时目录）。
- **恢复模式**：QEMU 自检新增 `recovery_selftest()`，验证清除 Wi-Fi/USB-IP/云配置、
  设置 `setup_once`、崩溃计数第 3 次触发并清零；真机网页入口已验证。
- **`dl` 下载任务**：服务端用例验证按 SHA 建任务、下发 `dl <task> <sha>`、重复下发、
  设备上报 `downloaded` 后任务状态落库、未知 SHA 返回 404（`harness.test.js`）；
  设备侧用例在 `tools/qemu_bridge_smoke.py --cloud --cloud-auto`（cloud fixture 提供
  `/firmware/v1/<sha>.dl`，创建任务后断言设备上报 `downloaded`）；cloud 镜像用
  `tools/build-n16r8.ps1 -Qemu -CloudTest` 构建（`build-qemu-cloud`）。
  - 2026-12-12 修复了两处过时的 USB/IP ACL 断言（QEMU 配网自检原本会在启动时 panic）：
    ACL 关闭时 USB/IP 允许、且 USB/IP 与打印/扫描同策略。
  - **已知限制（Windows QEMU）**：配网切到正常模式后，宿主机 `hostfwd` 到
    `192.168.4.50:80` 的连接被接受后立即关闭（`RemoteDisconnected`），设备侧已到
    `QEMU_SELFTEST ipp ready`；`test_setup` 的 LAN Web 检查因此中断，`dl` 步骤未执行。
    该场景应在 Linux/macOS 或 CI 上运行，或在 Windows 上先用固定 DHCP 租约/`guestfwd`
    对比 slirp 的静态地址转发。
- **管理台 Web UI**：`web/tests/admin-e2e.mjs`（`tools/preflight.ps1 -E2e`）用无头 Chromium
  覆盖真实登录表单、首次登录改密、重新登录、导航、固件上传表单与设备面板；没有浏览器时
  输出 SKIP 并返回 0。

## 虚拟打印机（Gadget）补充（2026-12-12）

真机缺口（GDI 冷启动下发、CAPT USB 链路）可以用 gadget 板补齐，不需要买打印机：

- `tools/virtual-printer/hp1020-ffs.c` + `run.sh`：在 Raspberry Pi Zero 等 OTG 板上以
  `03f0:2b17` 枚举，冷启动 ID 无 `FWVER:`；收到 128999 字节 sihp payload 后重绑为
  loaded（带 `FWVER:`），随后捕获 ZjStream；
- `tools/virtual-printer/capt-ffs.c` + `run-capt.sh`：`04a9:266a`（LBP3000）骨架，
  实现 QEMU fixture 的命令/应答状态机并捕获光栅块。

覆盖：真实 USB 枚举/传输 + 冷启动下发语义；**不覆盖** ASIC 时序、纸路与画质。
两台 daemon 均未在本机硬件上运行（无 gadget 板），README 记录了接线、预期设备侧
状态（`/api/printer-fw` 的 `usb_needs_fw` / `last_upload`）与离线解码命令。
