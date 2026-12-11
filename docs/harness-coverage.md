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

## preflight 的边界

`tools/preflight.ps1` 默认只跑：静态预算、host USB/IP、两种固件构建、托盘、web 单测、svelte-check、OTA 签名。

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
  `03f0:2b17` 枚举，冷启动 ID 无 `FWVER:`；收到 126151 字节 sihp payload 后重绑为
  loaded（带 `FWVER:`），随后捕获 ZjStream；
- `tools/virtual-printer/capt-ffs.c` + `run-capt.sh`：`04a9:266a`（LBP3000）骨架，
  实现 QEMU fixture 的命令/应答状态机并捕获光栅块。

覆盖：真实 USB 枚举/传输 + 冷启动下发语义；**不覆盖** ASIC 时序、纸路与画质。
两台 daemon 均未在本机硬件上运行（无 gadget 板），README 记录了接线、预期设备侧
状态（`/api/printer-fw` 的 `usb_needs_fw` / `last_upload`）与离线解码命令。