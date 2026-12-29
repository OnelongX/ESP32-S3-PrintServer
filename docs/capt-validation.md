# CAPT 第一阶段实施与验证记录

日期：2026-12-05（Asia/Shanghai）。书面规格经用户“确认”后实施。

## 2026-12-29 LBP3000 移植后复测

主机综合测试已通过。QEMU 使用独立的 8 MiB 四线 PSRAM 配置，工作台 USB 队列和故障恢复后的 IPP 作业均生成 44,016 字节，CRC32 为 `51081dc4`。独立 Hi-SCoA 解码器逐像素核对了两张不同的 600 dpi A4 测试页。300 dpi 用例检查作业完成和出纸命令。模拟器还覆盖短状态应答、无 IDENT 回应、缺失作业 ID 和预约被拒后的单次重试。

### 0.5.13 发布后的 RAW 9100 回传修复

已发布的 0.5.13 会把 IDENT 应答留在打印机端。后续源码对具备 USB 双向端点的已识别 CAPT 设备增加了控制应答回传。连接须以支持的查询帧开头，未知命令会让该连接恢复单向透传。每次最多缓存 512 字节应答，图像数据沿用流式转发。

LBP3000 模拟测试中，客户端保持发送端打开时收到分片的 14 字节 IDENT。连续发送两个查询并关闭发送端后，客户端按顺序收到 6 字节基本状态和 42 字节扩展状态。故意让模拟打印机不回应时，固件终止会话并释放队列。下一条 RAW 连接成功重放两页数据，收到作业 ID、两次 FIRE 和 JOB_END 确认，CRC32 仍为 `51081dc4`。详见 [LBP3000 离线复测](lbp3000-offline-print.md)。

真机 USB 时序、Windows 原厂驱动能否在标准 TCP/IP 端口上收发这些命令、实际出纸仍待确认。以下早期记录描述各自测试时的版本。

## 2026-12-25 参考侧 v2/v3 移植记录

本轮把参考侧 `oneprint/lite` 的 v2/v3 驱动主体移植进 `canon_capt.c`，用户已明确接受它会改动已验证的成功路径字节。下方 2026-12-05 的记录描述移植前的实现，不再描述当前代码。

- 握手：新增 `capt_go_online`、`capt_reserve`（被拒后回线重试一次）、`capt_release`（取消或失败时释放预约并发 JOB_END）、`capt_read_input_status`。数据分片改为 `0xFF00`，读超时 15 s。
- 应答：短于 36 字节的状态应答不再判失败，而是把作业切到 ACK-only 模式；压缩 BCD 长度只在 IDENT 应答上接受。
- 编码：`canon-capt-lbp3000` 改用参考侧官方位编码器，边距 96/120，官方页参数与 Hi-SCoA 参数，末尾补一个 EOB band；band 行数取 128（官方为 256），单个作业约 210 KB band 缓冲。
- 宣告：四个变体都宣告 `{300, 600}` dpi，300 dpi 输入缩放到 600 dpi 页面。
- 保留主仓状态位映射：bit7=busy、bit4=uninit、bit2=buffer-full、bit1=缺纸、status1 bit14=缺纸。bit9 主仓此前未解释，按参考侧新增为「需要输入」。参考侧的 `error-stays` 在此映射下没有对应位，已去掉。
- 用户接受的回退：无回读通道的作业在写任何字节前被拒绝；`page_begin`/`page_line` 参数校验失败不再锁存，`job_end` 可能补白并打印该页后返回成功；完成等待在解码计数前进后经过有界宽限期即接受，即使 `received != decoding`；buffer-full 等待被移除。设备计数回绕到 0 时被视为「解码器无页」，该页会停滞。
- 移植适配：25 ms 判别读改用 `printer_io_t` 契约（`>0` 字节、`0` 超时、`<0` 链路错误），不再依赖 ESP-IDF 不会设置的 `errno`；`bad-reply` 现在标记链路失步，`capt_release` 不再继续写。
- 验证：`host/capt_host` 1945 checks / 0 failures（基线已重钉），`tools/test_capt_sim.py` 2 项 OK，`tools/test_capt_evidence.py` 6 项 OK。`docs/capt-evidence.json` 中 `canon-capt-lbp3000` 的 `independent_reference` 降为 `not-established`、`firmware_emulator` 降为 `not-tested`，因为此前的 captdriver band 比对与 `qemu_bridge_smoke.py --lbp3000` 结果描述的是移植前的编码器与握手。
- 未验证：没有实机，移植后的字节、300 dpi 路径与 ACK-only 模式都没有出纸或真实应答证据。



## 本轮修改

沿用现有 `printer_driver_t` 和四组 `capt_variant_t`，不增加平行驱动框架、型号别名或固件运行依赖。

1. `canon_capt.c`：扩展状态必须包含驱动实际消费的全部页计数（末字段偏移 34，2 字节，即至少 36 字节载荷）。普通状态只要求 status0；无 read 的既有 dry-run 行为保留。
2. `canon_capt.c`：页面参数/状态或栅格顺序校验失败会锁存错误。之后的 job_end 不得把失败转成补白输出、FIRE 和成功。未报错的正常取消清理仍可补白/出纸，测试明确保留此行为。
3. `host/capt_host.c`：有界脚本传输，经公开回调运行，不包含生产 .c 获取静态函数。它是回归夹具，不是独立 CAPT 协议参考或实机模拟器。
4. `docs/capt-evidence.json`：只登记四个既有 CAPT 配置。身份来源是本地注册表，不冒充实机观察；匹配、编码回归、合成传输、独立参考、固件模拟器和实机证据分列。

不改变握手顺序、变体参数、压缩算法、输出分片大小、能力声明或 RAW9100 通道。

## 测试先行证据

原始 CAPT 源码尚未修改时先保存正常输出，再运行两个失败复现：

- 只返回 status0 的扩展状态被错误接受：page_end 和 job_end 返回成功，并发出 FIRE。
- page_line 从 y=1 开始被拒绝，但 job_end 仍补白、FIRE 并返回成功。

`/tmp/capt-standalone/red.log` 记录 9 条断言中的 6 条失败；最小修复后相同回归 9/9 通过。
原正常基线与最小修复后输出日志逐字节 cmp 一致。
这些缺陷在本地主机得到证明，尚未证明就是用户打印机故障的根因。
证据表测试先因不存在记录而 5/5 失败，填入四个记录后 5/5 通过。

### 正常输出基准

确定性输入见 `host/capt_host.c` 的 lines()，灰度源 640×265，间隔白行，剩余物理页补白。
FNV-1a 64 位覆盖全部 OUT 字节（不只栅格）；固定作业 ID 0x1234。此基准来自修复前实现，不代表协议正确性。

| 驱动 ID | A4 字节 / FNV | Letter 字节 / FNV |
| --- | --- | --- |
| canon-capt | 34352 / d3eefb98e18b0803 | 33024 / 91b7e43e20e9e380 |
| canon-capt-lbp3000 | 34334 / 91deaffd1ff0c6b9 | 33006 / 7a8f1270bca2c81a |
| canon-capt-v3 | 34332 / e9e628b7091bdc41 | 33004 / 323d33121a7b8d02 |
| canon-capt-lbp6000 | 34342 / f77b151c03160f88 | 33014 / 505113fab8d6c96b |

额外固定基准：LBP3000 A4 两页 68424 / 9240fc7277cce727；LBP6000 Letter RGB 噪声输入 199414 / 28fe05b0960066af。
四个变体均覆盖 A4/Letter、单页/双页和整页条带发送；输入可能是短源页面，通过补白走完全部物理页。
应答整包、逐字节、6 字节分片产生相同正常输出。参数顺序、GPIO/3000/6000 设置分支、首次初始化序列、最大栅格块和最后不足一带均有断言。

### 故障和资源

最终 CAPT 专用测试为 **1400 条断言，0 失败**，ASAN/UBSAN 开启。
包括五个分配点逐一故障、初始化/页面设置/栅格/页面结束/出纸/作业结束写失败、短状态、错误 opcode、非法长度、超时/断连及 1..41 字节应答前缀失败、忙/缓冲满/无纸/页计数等待失败、sync 失败、非法回调状态和能力拒绝。

分配注入最初使用 GNU --wrap。自审改为只在本地主机测试对象中通过编译器重命名 malloc/calloc/free：不修改生产接口，也不让默认 host 构建依赖 Apple ld 不支持的 GNU --wrap。两种实现均得到 1400/0，最终使用编译器版本。

| 纸张 | 四块数组合计 | Linux 64 位主机实测驱动作业峰值 | 最大单块 |
| --- | ---: | ---: | ---: |
| A4 | 122616 | 122792 | 62224 |
| Letter | 125928 | 126104 | 63904 |

主机峰值包含 176 字节作业结构，不包含分配器、输入行、测试夹具、USB/网络、栈；不是 S3 实测峰值。
每作业仅 5 次分配，逐页运行不新增分配，没有整页像素缓冲。
`sdkconfig.esp32s3` 及 defaults 启用 SPIRAM_USE_MALLOC、ALWAYSINTERNAL=16384；板端配置还保留 32768 内部 RAM。
这仅说明分配政策允许使用 PSRAM，不证明每次 malloc 的实际归属，也不能用主机数组合计推断整机余量。本轮未改分配策略。

## 可重复验证

在开发容器 esp32-print-diagnostic 的 /g1810-work：

```sh
make -C host -s capt_host bjl_host
host/capt_host
python3 tools/test_capt_evidence.py
GUTENPRINT=1 AIRPRINT=1 bash tools/run_tests.sh
```

在 Windows 当前仓库：

```powershell
& 'C:\Users\Administrator\AppData\Local\Programs\Python\Python313\Scripts\pio.exe' run -e esp32s3 -e qemu
```

两固件构建成功：S3 符号表 7325 函数，QEMU 4832 函数。
构建日志：Windows 临时目录 capt-standalone-build.log。

### 最终完整主机套件（退出 0 不等于全通过）

最终测试使用编译器分配重定向版本的夹具，完整命令退出码 **0**。
日志：容器 `/tmp/capt-standalone/full-native-final.log`。

- CAPT **1400 条断言 / 0 失败**，证据表 **5 项测试 / 全通过**；CAPT 专项运行未报告 ASAN/UBSAN 错误。
- 28 项 Gutenprint 命令流比较一致，保留已记录的空白行补齐差异。这些是既有 PIXMA 路径，不是 CAPT 独立协议参考。
- IPP 1.1 为 24/0，IPP 2.0 为 25/0；Everywhere 为 25/1，仍缺少 image/jpeg。URF/PWG 输出仍报告 DIFFER，既有输入几何差异未在本轮改动。
- 扫描清理共有 **3 个会话报告违规，分别 1、1、2 条，总计 4 条**；另外 4 个会话为 0。不可沿用较早目录审计运行的“共 2 条”数字。
- 完整套件的 `host/out/airprint.log` 和 `host/out/airprint-cancel.log` 各记录一次 UBSAN 诊断：`components/airprint/ipp.c:189:5`，空指针传给要求非空的第 2 参数。该位置不在本轮 CAPT 修改范围，未在此顺带修复；完整套件不能称为 sanitizer 全净。

本轮完整主机套件运行了两次，均退出 0；最终结论依据最后一次的实际日志和服务端诊断，不用退出码掩盖上述问题。

### QEMU 本轮结果（不是全通过）

使用刚生成的 QEMU 固件重建 16 MB 测试镜像，SHA256：
7904d47a01eeaf5e31ea428870a496f1fab90e9c9f5b93cdc0dad46ef1d8fc80。
运行既有隔离 Linux 适配器；退出码 **1**，日志 /tmp/capt-standalone/qemu.log，输出 /tmp/tmp.GBKaVAExTE。

- 直接测试页 300/600 dpi CRC：ff7b1f0b / b10887b8，均匹配。
- IPP 300 dpi：4e1055b4，明确 completed，匹配主机。
- IPP 600 dpi：本轮不是超时后的上一作业 CRC。job 14 明确 aborted，0 页/0 输出字节，driver-error；IPP 返回 server-error-internal-error。00000000 是本次零输出 CRC，不是打印成功，测试日志的 ok=1 只反映驱动清理，不能替代 IPP 作业状态。主机预期 7452fedb。
- 网页资源、ETag、状态和事件检查通过。
- 150 dpi A4 扫描 158071 字节，与主机一致。
- 300 dpi Letter 扫描 607 字节，预期 367685，因内存不足失败。
- 保留扫描超缓冲被拒绝，但清理记录 1 条 unread-reply 协议违规；不能把“正确拒绝”写成整个扫描用例无问题。
- IPP Everywhere 仍为 25/1，已知 image/jpeg 不支持；IPP 1.1 为 24/0，2.0 为 25/0。

QEMU 不模拟板上八线 PSRAM，不能用以上失败声称真实 S3 同样内存不足，也不能把它记作通过。
这是 PIXMA 的一般固件回归，不是四款 CAPT 的固件模拟器验证。适配器完成清理，没有遗留本轮 QEMU 进程。

## 未解决事项与验收边界

- CAPT 应答长度同时接受二进制/BCD，某些有效长度在分片下有歧义。本夹具有意用无歧义的扩展状态长度 42；不能据此声称覆盖所有真实应答长度。未在缺乏独立机型依据时更改长度规则。
- 没有独立 CAPT 输出解码/抓包参考，且未实机验证任何新增组合。
- RAW9100 依旧单向；缺少回传不是已经证明的用户故障根因。本轮不加入未设计的双向隧道。
- 不增加“支持机型”数量，不把四个本地配置或 3308 个目录匹配项记成实机支持数；6000 目标仍未达成。
- 一般 QEMU 验收仍不通过，第一阶段不得标为全面验收通过。实机需要另行授权。
- 没有自动提交、推送、刷机、OTA、重启、打开串口或真实打印/扫描。

## 2026-12-05 复核问题修复（后续轮次）

本节覆盖上文第一阶段之后的四项复核修复；上文 1400/0、5/5 和旧 QEMU 目录保留为历史记录，不是当前测试数量。

### 修复范围

- **新鲜计数**：依赖页计数的判断强制读取 XSTATUS，不依赖普通状态的 change 提示。发送当前页栅格前记录新鲜 decoding 基线；只有 received == decoding 且 decoding 已离开该基线时才允许 FIRE。出纸、最终完成均比较本页已确认的 FIRE 序号，不比较可能一起滞后的两个计数。保留各变体普通状态握手和无 read 的 dry-run，不假设设备计数每作业从零开始。
- **独立进度夹具**：received、decoded、printed、completed 可独立延迟或停滞。增加无 change、前页相等旧值、初值 0/7/65535、回绕、两页、第一页非零初值且延迟/永久旧值、出纸/完成旧相等对等用例。
- **NDEBUG**：夹具所有 assert 换成始终执行的 REQUIRE，初始化、回调和传输检查不随 NDEBUG 消失。额外在 page_begin 阶段独立检查短 XSTATUS 拒绝，避免新的进度门槛间接掩盖长度检查缺失。
- **精确字节证据**：仅给两份哈希绑定的 C 文件增加 text eol=lf。测试使用独立临时 Git 仓库，在 core.autocrlf=true 下实际 add/checkout-index 后比较完整字节，不动真实 Git index；同步证据表 SHA256。

### 专项验证

容器 `/tmp/capt-review-fixes/` 保存本轮日志；普通版和 NDEBUG 版均额外启用 `-fno-sanitize-recover=all`：

| 检查 | 实测结果 |
| --- | --- |
| 当前完整 CAPT 夹具 | 1924 条检查，0 失败 |
| 同一夹具加 -DNDEBUG | 1924 条检查，0 失败 |
| 换回复核前生产代码，运行当前 progress 用例 | 504 条检查，166 失败，退出 1 |
| 移除 received == decoding 等待 | 504 条检查，24 失败，退出 1 |
| 移除进度门槛 / 页前基线 / 强制新鲜计数 | 三种独立变异均被失败断言或 REQUIRE 拦截，退出 1 |
| 出纸回退为 out == decoding | 504 条检查，4 失败，退出 1 |
| 最终完成回退为 completed == decoding | 504 条检查，8 失败，退出 1 |
| -DNDEBUG 并移除短状态长度检查 | 独立 regressions 29 条检查，8 失败，退出 1 |
| 单独提取第一页初值/延迟/旧值用例，当前代码 / 移除页前基线 | 120/0 / 120 条检查中 56 失败 |
| 证据表（容器） | 6/6 通过 |
| Windows 本地 LF 实际检出及源文件 SHA256 两项 | 2/2 通过 |

正常四变体输出 FNV 基准继续由夹具逐项断言，均未改变。普通版和 NDEBUG 版专项日志没有 ASAN/UBSAN 报告；故意变异失败来自测试检查，不是 sanitizer 崩溃。以上是合成回归证据，不是独立 CAPT 协议正确性证明。

### 固件构建与隔离 QEMU

Windows `pio run -e esp32s3 -e qemu` 两个目标均 SUCCESS；没有刷写硬件。日志为 Windows 临时目录 `capt-review-fixes/firmware-build.log`。

| 目标 | RAM | Flash | 符号数 |
| --- | --- | --- | --- |
| esp32s3 | 75612 / 327680 | 1923691 / 4194304 | 7325 |
| qemu | 55556 / 327680 | 1438435 / 4194304 | 4832 |

当前 QEMU 测试镜像 SHA256：`4b7e419d1128326321d22b6720cc160b208e77b8c5b36ed9cf89ed3a7321001c`。
既有隔离适配器退出 1，输出 `/tmp/tmp.oFnciPJ2b3`，本轮日志 `/tmp/capt-review-fixes/qemu.log`：

- 直接 300/600 dpi CRC ff7b1f0b / b10887b8，均匹配；IPP 300 dpi CRC 4e1055b4 匹配。
- IPP 600 dpi job 14 明确 aborted，driver-error，0 页/0 输出字节；00000000 不是上一作业 CRC，也不是成功，主机期望 7452fedb。
- 网页、资源、ETag、状态事件通过；150 dpi A4 流式扫描 158071 字节匹配。
- 300 dpi Letter 扫描因内存不足仅 607 字节，预期 367685；保留扫描超缓冲拒绝，但清理有 1 条 unread-reply 违规。
- IPP 1.1 为 24/0，2.0 为 25/0，Everywhere 为 25/1（已知 JPEG 能力问题）。

本轮 QEMU 进程已退出。QEMU 不模拟板上八线 PSRAM；上述一般 PIXMA 路径失败仍未解决，不构成 CAPT 固件模拟器验证或真实 S3 结论。

不增加支持机型数，不宣称 6000 型号已支持；没有提交、推送、OTA、重启、串口或真实打印/扫描。

### 本轮最终完整主机回归

使用最终 1924 条检查版本及同步的证据表运行 `GUTENPRINT=1 AIRPRINT=1 bash tools/run_tests.sh`，退出 0。日志 `/tmp/capt-review-fixes/full-native-final.log`：CAPT 1924/0、证据表 6/6、28 项 Gutenprint 比较保持基准（保留既有空白补齐）。

仍有既有非 CAPT 诊断：IPP Everywhere 25/1（JPEG）；URF/PWG DIFFER；扫描清理 3 个会话分别报告 1/1/2 条违规，总计 4；`host/out/airprint.log` 与 `host/out/airprint-cancel.log` 各有一次 `ipp.c:189:5` 的 UBSAN 空指针参数诊断。本轮没有顺带改动这些路径，不能把完整套件退出 0 写成全面通过。

`host/Makefile` 和 `tools/run_tests.sh` 与本轮开工前快照逐字节一致。生产源码、夹具和证据表的 Windows/容器 SHA256 一致；保留了原有未提交修改。

## 2026-12-10 Host CAPT simulator and full fixture

- Added `host/capt_sim.c`: one-job virtual CAPT printer driven through the
  production `canon_capt.c` public callbacks. It writes the CAPT byte stream,
  covers all four local variants and A4/Letter, and is tested by
  `tools/test_capt_sim.py` with pinned bytes/FNV and CAPT packet parsing.
- The host build now defines `CAPT_POLL_SLEEP_MS=0` only for `capt_alloc.o`;
  the device default remains 100 ms. This makes the synthetic counter-stall
  tests deterministic and fast without changing production timing. A bounded
  zero-read guard prevents a pending synthetic read from hanging the fixture.
- Current MinGW host result: `capt_host` **1940 checks, 0 failures**; baseline
  811/0, regressions 29/0, faults 580/0, progress 504/0, replies 16/0.
- `capt_sim` all variants A4/Letter match the pinned baselines; `test_capt_sim`
  2/2 pass. `capt_reference_compare` remains 700 cases / 673 exact / 27 trailing
  padding / 0 unexpected.
- Still synthetic: no physical USB CAPT printer, CAPT ASIC timing, or paper
  acceptance. QEMU continues to use `src/qemu_capt_peer.h`; the independent
  decoder remains `tools/lbp3000_raster_verify.py`.
