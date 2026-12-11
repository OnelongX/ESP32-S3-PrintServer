# 虚拟 HP LaserJet 1020（Gadget）验证方案

目标：**不接真打印机**，验证 ESP32 的 HP GDI 冷启动下发整条链路：

```
ESP32 作为 USB Host
  → 枚举到 03f0:2b17（HP LaserJet 1020，冷启动，无 FWVER）
  → printer_fw_needs_upload() 触发 fw_upload_task
  → 把 printer_fw_store 里的 sihp1020.dl 写到 bulk OUT（126151 字节）
  → Gadget 校验 payload、重绑为“已加载”状态（带 FWVER）
  → 设备重新枚举、printer_fw_ready_for_jobs() 放行
  → 打印任务经 ZjStream 写入 bulk OUT，脚本落盘供离线解码
```

它补的正是 `docs/gdi-zjstream-harness.md` 里“未证明”的那一栏：**物理冷启动下发 + USB 枚举/传输**。仍不覆盖真实 ASIC 时序、纸张与色彩。

## 硬件

- Raspberry Pi Zero / Zero 2 W（或任意支持 peripheral 模式的板子），需要 **OTG 数据口**；
- 接线：Pi 的 OTG 口 ↔ ESP32 的 USB Host 口（VBUS 由 Host 提供；Pi 建议独立供电）；
- 不要经过 HUB。

`/boot/config.txt`：

```
dtoverlay=dwc2,dr_mode=peripheral
```

内核模块：`libcomposite`、`dwc2`。

## 构建与运行

```sh
cd tools/virtual-printer
cc -O2 -Wall -o hp1020-ffs hp1020-ffs.c
sudo ./run.sh
```

`run.sh` 会：

1. 在 configfs 里建 `03f0:2b17` 的 gadget（打印机类，bulk OUT/IN，64 字节）；
2. 以 **cold** 模式启动 daemon：IEEE-1284 ID **不含** `FWVER:`；
3. 设备把 `sihp1020.dl` 写到 bulk OUT，累计 126151 字节后 daemon 退出码 10；
4. 脚本**解绑并以 loaded 模式重绑** gadget：ID 带 `FWVER:20051014;`；
5. 设备重新枚举后开始打印，ZjStream 落到 `/tmp/hp1020-print.bin`。

## 设备侧要观察什么

```
GET /api/printer-fw
  usb_needs_fw: true        ← 冷启动识别
  last_upload: ...          ← fw_upload_task 进度/结果
  after reload: usb_needs_fw: false, FWVER 出现
```

打印任务恢复后，抓 `/tmp/hp1020-print.bin`，离线校验：

```sh
python3 tools/bjl_decode.py /tmp/hp1020-print.bin
```

## 局限（如实说明）

- Gadget 只模拟“冷启动 → 下发 → 重新枚举”的行为语义，**不模拟** HP ASIC 的真实时序、
  握手细节和纸路；
- sihp payload 必须是 policy 钉死的那一份（长度 126151 / SHA-256 `c14fdf0a…`），
  否则设备端 `printer_fw_payload_error` 会拒绝；
- 重绑定会短暂断开枚举，设备端可能记一次重新连接，属于预期；
- CAPT（Canon LBP3000）可以用同一套 gadget 骨架替换描述符与握手，但 CAPT 的
  ASIC 语义未知，只能做“流收发 + 解码”级验证。

## 为什么不用 QEMU

QEMU 的 ESP32-S3 机器没有 OTG 控制器，无法跑 USB Host 路径；host 侧 `capt_sim` /
`bjl_host` 只覆盖驱动/编码器。Gadget 方案是“无真机”下最接近真实 USB 链路的做法。

## CAPT（Canon LBP3000）骨架

同一套 gadget 机制，换成 CAPT 型号：

```sh
cc -O2 -Wall -o capt-ffs capt-ffs.c
sudo ./run-capt.sh
```

- 枚举 `04a9:266a`（LBP3000），vendor-specific 接口（0xFF），bulk OUT/IN；
- `capt-ffs` 实现 `src/qemu_capt_peer.h` 的命令/应答状态机：
  命令 `[cmd u16][total u16][payload]`，应答按 6 字节分片；
- 光栅块（`0xc0a0`）落到 `/tmp/lbp3000-raster.bin`，用
  `tools/lbp3000_raster_verify.py` 解码；
- 只验证 USB/命令/应答/光栅流，**不验证** CAPT ASIC 真实时序与出纸。

已知不确定点（需真机抓包确认）：

- LBP3000 真实接口类/端点布局（这里按 vendor-specific 0xFF 建模）；
- 各命令的应答长度与字段（取自 QEMU fixture 的模型）；
- CAPT v3（LBP3010/3100）差异。