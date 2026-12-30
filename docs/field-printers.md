# 四款打印机的本地适配与验收

以下记录适用于 OnePrint 0.5.7。四款机型均已通过离线测试，实际出纸和扫描仍需真机验证。驱动匹配或 USB 写入成功不能单独证明打印机已出纸。

| 机型与 USB 标识 | 选择条件 | 固件行为 | 真机重点 |
|---|---|---|---|
| 爱印 T300 `353d:121a` | AiYin、T300、TSP 或 TSPL/TSPL2 | `aiyin-t300`，黑白 300 dpi，100 × 150 mm 间隙标签 | 先校纸，确认 2 mm 间隙、首张方向和连续两张走纸 |
| Canon MF4700 Series `04a9:2774` | Canon、MF4700 系列、同时声明 LIPSLX 和 CPCA | 实验性复用 `canon-ufrii-jbig600`，300/600 dpi 输入，600 dpi 单色引擎 | 记录准确子型号。确认面板结束处理，连续两页正常，检查双向状态和取消恢复 |
| Canon G3030 series `04a9:1105` | Canon、G3030、IVEC，已取得标准 7/1/4 USB 接口 | `generic-ipp-usb`，先查询光栅能力，再用 URF 或 PWG，检查任务响应 | 检查真实支持格式、纸张及彩色照片。512 KiB 以上 chunked 作业自动切换 USB 流式直出，未启用共用接口扫描 |
| Epson L1110 Series `04b8:00a8` | EPSON、L1110 系列、ESCPR 或 ESCPR1 | `epson-l1110-escpr`，300 或 360 dpi 输入，按 360 dpi 输出 | 检查页面四边、色块及第二页。旧 L1119 配置保留待核对，不作为默认选择 |

## 资料及验证方法

- [爱印官方下载页](https://www.aiyin.com/driver-download/)中的 [AiYinEx Linux 3.3.6.628](https://www.aiyin.com/vendor/download.php?file=AiYinEx1-Printer-Driver_3.3.6.628.zip)，`AiYinEx/PPDs/T300.ppd` 声明 `Personality: tspl`、`DefaultResolution: 300x300dpi` 和 `DefaultPageSize: w283h425`。仅按 PPD 参数实现，未打包厂商滤镜。其他 TSP 设备不继承此规则。
- Epson ESC/P-R 1.8.10 的 `Epson-L1110_Series-epson-escpr-en.ppd` 及合成 A4 页面参考输出。纸面为 2976 × 4209 点，可打印区为 2892 × 4125 点。未找到对这批旧固件中 `epson-l1119-v3` 的等效性证明。
- `host/drivers_host` 检查四款型号选择、错误指令集、CPCA 包边界、TSPL 行宽、ESC/P-R 页面头和分段 IPP 响应。USB 描述符检查运行 `python tools/test_usb_selector.py`。
- L1110 另用 300 dpi 彩色、300 dpi 灰度和 360 dpi 彩色三张合成 A4 页面测试。独立解码每行压缩数据，核对 2892 × 4125 个输出像素、颜色通道和首末行位置。此项验证固件的缩放和编码逻辑，尚未测量实物边距与颜色。
- 工作台构建后在 web 目录运行 `node tests/workbench.mjs --print-quality`。模拟桌面和移动端都检查 T300 发出的 URF 为 1181 × 1772、300 dpi、8 位灰度。
- 测试仅使用合成图案。现场验收若打印机持续处理或无出纸，请先核对设备状态及队列，避免重发导致重复出纸。
