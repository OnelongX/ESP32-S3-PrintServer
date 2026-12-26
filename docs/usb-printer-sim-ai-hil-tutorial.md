# 打印机模拟器与打印盒子闭环测试教程

> 适用对象：需要让另一个 AI、测试脚本或工程师操作 `usb-printer-sim`，并验证“电脑/网络任务 → 打印盒子 → USB 模拟打印机 → 页面还原”的完整链路。
>
> 更新时间：2026-12-22

## 1. 测试目标

本教程把系统拆成三个角色：

- **上位机**：Windows 或 Linux，负责发起 IPP、RAW 9100 或驱动打印任务，运行测试命令和保存报告。
- **打印盒子 DUT**：被测打印服务器、ESP32-S3、OpenWrt 或 Padavan 设备。它的 USB Host 口连接模拟器，网络侧接收上位机打印任务。
- **USB 打印机模拟器**：运行在树莓派 Zero W v1.1 或 Linux OTG 板上，向打印盒子呈现指定的 USB VID:PID、IEEE1284 ID、接口和协议人格，并捕获盒子发来的打印数据。

闭环成功必须同时满足：

1. 盒子发现并枚举模拟器的 USB 打印机身份。
2. 盒子能把上位机的任务转换成当前画像对应的协议流。
3. 模拟器收到完整任务并结束成页。
4. 模拟器能还原页面，页数、尺寸、方向和像素质量符合测试样张。
5. 盒子状态、模拟器状态和测试报告中的型号、VID:PID、协议一致。

目录收录或驱动名称只能证明“有资料”，不能单独证明闭环通过。

## 1.1 兼容性列表和状态含义

快速查看型号分类请打开 [`COMPATIBILITY_LIST.md`](COMPATIBILITY_LIST.md)。逐条审计记录在 [`COMPATIBILITY_LEDGER.md`](COMPATIBILITY_LEDGER.md)。当前资料包含 68 个正式模拟器画像、94 条 brlaser PPD 目录记录、154 条 Foomatic 记录和 104 条 PDF 清单记录，其中 29 个 Brother 规范型号名已有 CUPS/brdecode 生成与解码记录。

给其他 AI 分配测试任务时，应把型号状态写成以下四类之一：

| 状态 | 判定含义 |
| --- | --- |
| `pass` | USB 枚举、任务接收、成页、页面还原和质量门槛全部通过。 |
| `fail` | 已执行闭环，但协议、页数、尺寸、方向或像素质量未通过。 |
| `catalog-only` | 只有 CUPS/Foomatic/PDF 名称或协议线索，没有型号级闭环证据。 |
| `blocked` | 缺少 USB 身份、协议样本或固件握手，无法完成有效测试。 |

列表中的画像数量不等于实体打印机兼容数量。每个型号仍需按照本教程的标准流程生成自己的测试记录。

## 2. 物理连接和网络拓扑

推荐拓扑如下：

```text
Windows/Linux 上位机
        │ Wi‑Fi/有线局域网
        ├─────────────── 打印盒子 DUT
        │                    │ USB Host
        └─────────────── 树莓派 Zero W 模拟器
                             │
                 中间标有 USB 的 Micro‑USB OTG 口
```

树莓派 Zero W v1.1 的连接方式：

- **PWR 口**接稳定 5V 供电。
- **中间标有 USB 的 OTG 口**接打印盒子的 USB Host 口，负责 USB 数据通信。
- 树莓派和上位机应在同一局域网。打印盒子如果通过网络接收任务，也要能访问上位机或与上位机处于同一网段。

默认端口：

| 端口 | 作用 | 访问方 |
| --- | --- | --- |
| TCP 19100 | 模拟器 JSON 控制面 | 上位机、Web 控制台 |
| TCP 8080 | Web 控制台和页面预览 | 浏览器、上位机 |
| TCP 9100 | 打印盒子常见 RAW 打印入口 | 上位机 → DUT |
| TCP 631 | 打印盒子 IPP 入口 | 上位机 → DUT |

## 3. 树莓派首次部署

树莓派 Zero W v1.1 使用 32 位 Raspberry Pi OS Lite。首次启动后从 Windows 上传源码包：

```powershell
scp "E:\打印机模拟器\usb_printer_simulator.zip" onelong@raspberrypi.local:~/
ssh onelong@raspberrypi.local
```

在树莓派 SSH 中安装并启用服务：

```bash
sudo apt-get update
sudo apt-get install -y unzip
unzip -q ~/usb_printer_simulator.zip
cd ~/usb_printer_sim
sudo bash scripts/setup_rpi_zerow.sh
sudo reboot
```

重启后检查 USB OTG 和服务：

```bash
ls /sys/class/udc
sudo systemctl status usb-printer-sim.service --no-pager
sudo systemctl status usb-printer-sim-web.service --no-pager
```

正常时应看到类似 `20980000.usb` 的 UDC 名称，两个服务均为 `active (running)`。

如果需要修改开机默认画像：

```bash
sudoedit /etc/default/usb-printer-sim
sudo systemctl restart usb-printer-sim.service
```

修改 `SIM_PROFILE` 后，画像路径必须是树莓派本机路径，例如：

```text
/home/onelong/usb_printer_sim/profiles/brother_mfc7360_gen1.yaml
```

## 4. 启动和确认模拟器

树莓派服务已经运行时，不要再启动第二个进程占用 19100。先从上位机检查：

```powershell
curl.exe http://raspberrypi.local:8080/api/status
curl.exe http://raspberrypi.local:8080/api/profiles
```

也可以在树莓派上直接查看控制面：

```bash
cd ~/usb_printer_sim
python3 -m usb_printer_sim.cli ctl status
python3 -m usb_printer_sim.cli list-profiles --dir profiles
```

状态中重点检查：

- `profile_name`
- `vid_pid`
- `persona_type`
- `ieee1284_id`
- `captured_pages`
- `diagnostics.bytes_received`
- `diagnostics.protocol_errors`
- `diagnostics.warnings`

Web 控制台：

```text
http://raspberrypi.local:8080
```

也可以使用树莓派 IP：

```text
http://<树莓派IP>:8080
```

## 5. 切换模拟打印机画像

### 5.1 通过 Web 控制台

打开 `http://<树莓派IP>:8080`，在画像库中搜索型号，点击“热切换”。热切换会重新枚举 USB，打印盒子通常需要等待 1–3 秒重新识别设备。

### 5.2 在树莓派本机用 CLI

```bash
cd ~/usb_printer_sim
python3 -m usb_printer_sim.cli ctl switch \
  --profile profiles/brother_mfc7360_gen1.yaml
```

切换后确认：

```bash
python3 -m usb_printer_sim.cli ctl status
```

### 5.3 从上位机调用 Web API

Web 服务会在树莓派上解析画像路径，因此请求中的路径必须是树莓派上的路径：

```powershell
$body = @{ profile = "/home/onelong/usb_printer_sim/profiles/brother_mfc7360_gen1.yaml" } | ConvertTo-Json
Invoke-RestMethod `
  -Uri "http://192.168.1.6:8080/api/switch" `
  -Method Post -ContentType "application/json" -Body $body
```

切换完成后重新读取：

```powershell
Invoke-RestMethod http://192.168.1.6:8080/api/status | ConvertTo-Json -Depth 10
```

不要在 Windows 上用 CLI 直接发送树莓派不存在的本地路径。远程 CLI 会把路径解析成上位机路径，树莓派无法加载该文件。远程操作优先使用 Web API，或先 SSH 进树莓派再执行 CLI。

## 6. 每次测试的标准流程

每个型号都按以下顺序执行，避免上一份任务污染下一份任务：

### 6.1 清空历史捕获

```powershell
Invoke-RestMethod `
  -Uri "http://192.168.1.6:8080/api/clear-pages" `
  -Method Post
```

或者在树莓派上执行：

```bash
python3 -m usb_printer_sim.cli ctl clear-pages
```

### 6.2 切换并记录身份

记录以下字段：

```text
profile_name
vid_pid
persona_type
ieee1284_id
```

### 6.3 等待盒子重新枚举

盒子侧应记录 USB 插拔和设备识别结果。Linux 盒子可查看：

```bash
dmesg -w
lsusb
```

盒子识别到的 VID:PID、IEEE1284 ID 和模拟器状态必须一致。

### 6.4 从上位机发任务

闭环测试可以选择盒子实际支持的入口：

- **IPP**：使用 CUPS、Windows IPP 队列或盒子自己的 IPP API。
- **RAW 9100**：使用 `nc`、`Test-NetConnection` 配合打印任务，或盒子内置 RAW 转发。
- **Windows 标准驱动**：在 Windows 打印队列中选择盒子对应的打印机，打印校准页或 PDF。

如果只验证 USB 南向链路，可以先用项目自带矩阵工具。它会生成校准页、通过盒子的 IPP/9100 入口发任务，再从模拟器拉取页面。下面命令应在**树莓派 SSH 终端**执行，因为 `profiles/` 和 `--profile` 路径必须在模拟器主机上存在：

```bash
cd ~/usb_printer_sim
python3 -m usb_printer_sim.cli run-matrix \
  --dut-host <打印盒子IP> \
  --ipp-port 631 \
  --raw-port 9100 \
  --sim-host <树莓派IP> \
  --sim-port 19100 \
  --profiles-dir profiles \
  --report-dir reports \
  --settle-ms 1500
```

第一次联调先只跑一个已知画像，不要直接遍历整个目录：

```bash
rm -rf /tmp/one-profile
mkdir -p /tmp/one-profile
cp profiles/brother_mfc7360_gen1.yaml /tmp/one-profile/
python3 -m usb_printer_sim.cli run-matrix \
  --dut-host <打印盒子IP> \
  --sim-host 127.0.0.1 \
  --sim-port 19100 \
  --profiles-dir /tmp/one-profile \
  --report-dir reports/mfc7360 \
  --settle-ms 1500
```

单型号通过后再扩大范围。`cups_catalog.json` 中标为目录收录的名称不是可直接遍历的真实协议画像，矩阵报告应保留为 `catalog-only` 或跳过，不能因为名称出现在 Web 列表中就判定通过。

跨网段或没有 mDNS 时增加：

```bash
--skip-mdns
```

### 6.5 轮询捕获状态

```powershell
1..30 | ForEach-Object {
  $s = Invoke-RestMethod http://192.168.1.6:8080/api/status
  $s.status | Select-Object profile_name,vid_pid,persona_type,captured_pages,diagnostics
  Start-Sleep -Seconds 2
}
```

查看页面摘要：

```powershell
Invoke-RestMethod http://192.168.1.6:8080/api/pages | ConvertTo-Json -Depth 10
```

有页面时打开完整 PNG：

```text
http://192.168.1.6:8080/api/pages/0/image
```

页面编号从 0 开始。

## 7. 页面判定标准

页面还原后至少检查以下项目：

| 检查项 | 通过条件 |
| --- | --- |
| USB 枚举 | 盒子看到预期 VID:PID 和 IEEE1284 ID |
| 数据接收 | `bytes_received` 增加，`protocol_errors` 为空 |
| 成页 | `captured_pages` 页数与发送页数一致 |
| 几何 | `width`、`height`、`dpi` 与画像和纸张设置一致 |
| 内容 | 校准页文字、四角标记和方向箭头均存在 |
| 方向 | 双面任务按设置翻转，未出现 180° 方向错误 |
| 像素质量 | 可解码协议使用 `SSIM >= 0.98` 作为默认门槛 |
| 失败状态 | 故障注入后盒子正确报告缺纸、卡纸、开盖或离线 |

手工比较 PNG：

```bash
python3 -m usb_printer_sim.cli compare-png \
  --rendered reports/rendered_pages/page-1.png \
  --reference reports/reference/page-1.png \
  --min-ssim 0.98
```

双面短边翻转测试：

```bash
python3 -m usb_printer_sim.cli compare-png \
  --rendered reports/rendered_pages/page-2.png \
  --reference reports/reference/page-2.png \
  --min-ssim 0.98 \
  --expect-tumble-180 true
```

矩阵测试完成后查看：

```text
reports/compatibility_report.html
reports/compatibility_report.json
reports/junit_report.xml
```

## 8. 通过 Web API 注入故障

缺纸：

```powershell
Invoke-RestMethod `
  -Uri "http://192.168.1.6:8080/api/fault" `
  -Method Post -ContentType "application/json" `
  -Body '{"paper_empty":true}'
```

卡纸、开盖和离线：

```powershell
$body = @{ paper_jam = $true; cover_open = $false; offline = $false } | ConvertTo-Json
Invoke-RestMethod -Uri "http://192.168.1.6:8080/api/fault" -Method Post -ContentType "application/json" -Body $body
```

恢复正常：

```powershell
$body = @{ paper_empty = $false; paper_jam = $false; cover_open = $false; offline = $false; bulk_out_delay_ms = 0 } | ConvertTo-Json
Invoke-RestMethod -Uri "http://192.168.1.6:8080/api/fault" -Method Post -ContentType "application/json" -Body $body
```

测试盒子的 USB 背压处理：

```powershell
$body = @{ bulk_out_delay_ms = 100 } | ConvertTo-Json
Invoke-RestMethod -Uri "http://192.168.1.6:8080/api/fault" -Method Post -ContentType "application/json" -Body $body
```

故障测试必须在单独任务中执行，完成后恢复所有故障位并再次清空页面。

## 9. 拉取原始数据和页面

页面预览接口会优先读取已完成页面。如果服务内部页面列表为空但有完整原始缓存，Web 服务会尝试从 raw capture 恢复页面。

通过控制面拉取原始 USB 数据：

```bash
python3 - <<'PY'
import base64, json, socket
host = "<树莓派IP>"
port = 19100
with socket.create_connection((host, port), timeout=10) as s:
    s.sendall(b'{"cmd":"dump_raw"}\n')
    data = b""
    while True:
        part = s.recv(65536)
        if not part:
            break
        data += part
obj = json.loads(data)
raw = base64.b64decode(obj["raw_b64"])
open("capture.raw", "wb").write(raw)
print("saved", len(raw), "bytes")
PY
```

拉取结构化页面：

```bash
python3 - <<'PY'
import base64, json, socket
host = "<树莓派IP>"
with socket.create_connection((host, 19100), timeout=10) as s:
    s.sendall(b'{"cmd":"dump_pages"}\n')
    data = b""
    while True:
        part = s.recv(65536)
        if not part:
            break
        data += part
obj=json.loads(data)
for page in obj.get("pages", []):
    out=f"page-{page['page_index']}.{page['format']}"
    open(out,"wb").write(base64.b64decode(page["payload_b64"]))
    print(out, page["width"], page["height"], page["dpi"])
PY
```

`dump_raw` 是协议调查证据，`dump_pages` 是页面级验证证据。两者都要保留时，用型号、日期和任务编号命名文件。

## 10. 只做软件回环时的自测

没有物理盒子时可以验证模拟器和编排器本身：

```bash
cd ~/usb_printer_sim
python3 -m usb_printer_sim.cli run-matrix \
  --profiles-dir profiles \
  --report-dir reports-loopback \
  --self-test-loopback
```

完整自动入口：

```bash
python3 scripts/run_auto_test.py \
  --self-test-loopback \
  --report-dir reports-loopback
```

软件回环通过只能说明模拟器协议状态机和编排器工作，不能代替真实打印盒子的 USB、驱动和内存压力测试。

## 11. 给其他 AI 的可复制执行指令

把以下内容连同实际 IP 发给执行测试的 AI：

```text
你正在执行打印盒子闭环测试。

角色和地址：
- 上位机：当前终端
- 打印盒子 DUT：<DUT_IP>
- USB 打印机模拟器：<SIM_IP>
- 模拟器控制面：TCP 19100
- 模拟器 Web：TCP 8080
- DUT IPP：TCP 631
- DUT RAW：TCP 9100

每个型号按以下顺序执行：
1. GET http://<SIM_IP>:8080/api/status，记录 profile_name、vid_pid、persona_type、ieee1284_id。
2. POST http://<SIM_IP>:8080/api/clear-pages。
3. POST http://<SIM_IP>:8080/api/switch，profile 使用模拟器主机上的绝对路径。
4. 等待 USB 重新枚举，并确认 DUT 识别到预期 VID:PID。
5. 通过 DUT 的 IPP 或 RAW 入口发一页校准任务。
6. 每 2 秒读取 /api/status，直到 captured_pages 出现目标页或超时。
7. 读取 /api/pages 和 /api/pages/<index>/image，保存 PNG、JSON 状态和原始任务哈希。
8. 检查页数、width、height、dpi、方向、四角标记和 SSIM。
9. 保存一条结果，字段包括型号、VID:PID、协议、DUT 驱动、发送入口、接收字节数、页数、尺寸、SSIM、错误、耗时。
10. 完成后清空页面，再测试下一个型号。

判定规则：
- 目录收录不等于通过。
- `0000:0000` 协议族画像不等于真实 USB 身份。
- HP LaserJet 1020 在没有完成固件冷启动握手前不得标记为通过。
- Brother DCP-7380 当前 PID 资料有冲突，不得自动映射成 HL-L2380DW 或 MFC-7380。
- 没有页面、页数不符、协议错误、尺寸错误或 SSIM 低于门槛时，标记失败并保留 raw capture。
```

## 12. 常见问题

### 盒子看不到 USB 设备

1. 确认数据线接的是树莓派中间 `USB` OTG 口，而不是 PWR 口。
2. 确认树莓派存在 UDC：`ls /sys/class/udc`。
3. 查看服务日志：

   ```bash
   sudo journalctl -u usb-printer-sim.service -n 100 --no-pager
   ```

4. 切换画像后等待重新枚举，再在盒子上查看 `lsusb` 或 USB 日志。
5. 确认没有第二个模拟器进程占用 19100 或 UDC。

### 8080 能打开但页面为空

1. `/api/status` 中确认 `diagnostics.bytes_received` 是否增加。
2. 如果字节数为 0，问题在盒子 USB 枚举、驱动选择或数据转发之前。
3. 如果字节数增加但没有页，保留 `/api/status` 和 `dump_raw`，再按当前协议解码。
4. 如果 `dump_raw` 有完整数据，刷新 `/api/pages`，Web 服务会尝试 raw recovery。

### 页面有数据但还原失败

记录 `format`、`width`、`height`、`dpi` 和 `protocol_errors`。不要把“收到字节”判为打印成功。需要确认当前画像的解码器是否覆盖该协议，或把 raw 文件交给协议分析流程。

### 矩阵测试超时

- 增大 `--settle-ms`，例如 `3000`。
- 先只跑一个画像，确认单机闭环后再遍历全部画像。
- 如果盒子只有 IPP 或只有 RAW，关闭不存在的入口或直接使用单协议测试。
- 跨网段时使用明确 IP，并加 `--skip-mdns`。

## 13. 结果记录模板

每个型号保存一条 JSON 或表格记录：

```text
run_id
started_at
profile_name
brand_model
vid_pid
ieee1284_id
persona_type
dut_firmware
northbound_transport   # IPP / RAW9100 / Windows driver
usb_enumerated
job_sha256
raw_bytes
captured_pages
page_width
page_height
dpi
ssim
orientation_ok
protocol_errors
warnings
fault_test_result
elapsed_ms
verdict                 # pass / fail / catalog-only / blocked
artifacts               # PNG、raw、status JSON、matrix report
```

`pass` 只用于完成闭环且达到判定标准的记录。只有目录或协议族画像时使用 `catalog-only`，缺少必要抓包、固件握手或 USB 身份时使用 `blocked`。
