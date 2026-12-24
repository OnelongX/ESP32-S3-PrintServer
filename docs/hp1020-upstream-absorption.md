# HP 1020 上游开源实现吸收记录

更新：2026-12-24。本轮只改代码与常量，没有刷机、没有下发固件、没有打印，也没有提交。

## 结论

OnePrint 早就有 1020 的 ZjStream 打印驱动（`components/printers/hp_zjstream.c`，覆盖
1020 / 1020 Plus / 1018 / 1022 / 1022n / 1022nw），冷启动固件缓存与 USB 下发也已存在。
本轮吸收的是**固件正确性、校验与下发健壮性**，以及 1020 家族的小纸张与信封支持。

## 来源与许可证

| 来源 | 许可证 | 吸收了什么 | 没有吸收什么 |
| --- | --- | --- | --- |
| `1745761934/hp1020-macos` | MIT | 固件封装分类规则（ACL/PJL 对比裸 ELF / beef / date+ELF）、已知好坏固件对照、USB 下发要点（停摆清除后从偏移续传、有限重试、下发前后读设备 ID） | Objective-C/IOKit 代码、foo2zjs（GPL）依赖、仓库内的厂商固件 blob |
| `Orthodox2000/hp-laserjet-1020-linux` | MIT | 固件陷阱说明、正确镜像的字节数与 md5、ACL/PJL 判定、必须匹配 `FWVER:20080222` 的判据 | 其 shell 脚本与 systemd/udev 装置 |
| `FrankThomsen-2026/hp-laserjet-1022-macos-driver` | MIT-0 | 纸张尺寸与可打印边距、信封介质走 PJL `MEDIATYPE` 的做法 | 其 PCL 5e 帧（见下方冲突） |
| `DWCD-Bingo/ESP32-PrintBridge` | PolyForm + GPL 派生 | 无 | 全部（仓库既定口径） |

厂商固件 blob 不进入源码、网页或 OTA；OnePrint 仍只接受用户自行提供并确认有权使用的文件。

## 实测证据

两份文件都在本机从公开来源下载并计算哈希（`build/hp-online-source-review/`，已被 gitignore）：

| | 旧准入（2026-12-24 之前） | 现准入 |
| --- | --- | --- |
| 字节数 | 126,151 | 128,999 |
| SHA-256 | `c14fdf0af84d1df40545eef7c7d4e2e07dd58fe933e14cc7c29697209e87cd01` | `9a6d03c858d9cf64ba86fdbe6cf0beec1297d2e45e606162b19f3857efae4ff4` |
| md5 | `86403c3b9c64eae8aeb0e68abf5cb5ff` | `0cd1ac3a4f6cb7995e99deffff840927` |
| 封装 | ACL/PJL，构建日期 20041129 | ACL/PJL，构建日期 20080822 |
| 加载后 | `FWVER:20041129`（上游标记：回显版本但成像失败、出白纸） | `FWVER:20080222` |

旧文件与 `src/printer_fw_policy.c` 里钉死的值完全一致，也就是说 OnePrint 之前准入的正是"出白纸"的那一版；
而 `printer_fw_needs_upload()` 只要看到非空 `FWVER:` 就认为已就绪，旧固件回显 `20041129` 也会放行打印。

## 改动

- `src/printer_fw_policy.c/.h`：1020 换成上表右列；profile 新增 `fwver` 字段（1018 为 `NULL`，即不钉版本）；
  新增 `printer_fw_device_fwver()` 与 `printer_fw_fwver_ok()`。
- `src/printer_fw_format.c/.h`（新增）：封装分类，只有 ACL/PJL 可推送。
- `src/printer_fw_store.c`：就绪判据要求钉住的运行时版本；下发前（占用 USB 之前）校验封装；
  版本不符时给出明确原因；HTTP 上传被拒时说明载荷是哪种封装；固件下发遇端点停摆时有限次恢复并从已接受偏移续传。
- `src/usb_printer.c/.h`：新增 `usb_printer_out_recoverable()` 与 `usb_printer_recover_out_stall()`，
  仅对固件下发生效；打印数据永不按此恢复（重放会重复出纸）。
- `components/printers/hp_zjstream.c`：经典 1018/1020/1022 驱动新增 A5、B5、A6、DL、C5、C6、Monarch、#10
  （`DMPAPER_*` 取值核对自 wingdi.h），信封追加 `@PJL SET MEDIATYPE=ENVELOPE`；A4/Letter 字节不变。
- 同步常量：`server/oneprint-api/*`、`server/oneprint-control/server.js`、`tools/oneprint_adapter.py`、
  `tools/virtual-printer/*`、`tools/hp-gdi-30-printcheck`、`docs/hp-coldboot-safety.md`、
  `docs/hp-gdi-sihp1020.md`、`docs/printbridge-hp1020-family-coverage.md`、`docs/harness-coverage.md`。
  带日期的历史记录（`docs/hp-online-*.md`、`docs/comprehensive-validation-2026-12-09.md`、`docs/superpowers/specs/*`）
  保留原值，它们记录的是当时的准入。

## 迁移影响

- 已缓存的 126,151 字节文件不再准入，需要重新上传 128,999 字节的新文件。
- 云端必须以新 SHA-256 重新发布 `/firmware/v1/9a6d03c8….dl`（公开与私有路径），否则在线获取会失败；
  服务器常量已同步，但产物上传不在本轮范围内。
- 正在运行旧固件的打印机：不放行打印，也不在运行中自动重发；需要给打印机断电重上电才会重新下发。
- 虚拟打印机工具的"已加载"ID 改为 `FWVER:20080222`，否则会被新判据判为未就绪。

## 验证

- `host/printer_fw_format_host`：28 checks, 0 failures。
- `host/printer_fw_host`：2408 checks, 0 failures（含版本门禁、格式门禁、停摆恢复与有界重试）。
  本机缺 OpenSSL 头文件，这份测试是用 `build/shim` 里的本地 SHA-256 垫片编译的，仓库测试平台未改。
- `host/printer_fw_manifest_host`：0 failures。
- `bjl_host selftest`：OK，A4/Letter 的 CRC 锁未变。
- 纸张自检（临时程序，未入库）：10 种纸张全部编码成功，`DMPAPER` 取值正确，仅信封带 PJL 介质。
- N16R8 固件构建：`usb_host_probe.bin` = `0x2a7700`，app 分区 `0x400000`，剩余 34%。

## 未做与未验证

- **纸盒选择没有实现**：`printer_driver_t` 没有 source/media 参数，上游的纸盒码是 PCL `&l#H`，
  ZjStream 侧没有已核实的映射，因此 `ZJI_DMDEFAULTSOURCE` 保持自动（7）。
- **1022 的 PCL 与 ZjStream 冲突**：MIT-0 驱动发 PCL 5e，而 cherrchen 的实机验证与 edla 的实机反馈都说
  1022 只吃 ZjStream、PCL 会出垃圾或白纸，因此没有移植其 PCL 帧。
- **小纸张居中进纸（center-feed）没有实现**：会改变栅格几何，需要实机验证。
- **1018 的 129,143 字节准入文件**没有找到独立证据，本轮未动。
- **真机零验证**：没有在 ESP32-S3 + 真实 1020 上验证新固件下发、停摆恢复、版本门禁、纸张或信封。
