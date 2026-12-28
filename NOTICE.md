# 代码来源与分发

项目自有代码采用 GPL-2.0-or-later。请在分发对应二进制时同时提供相同版本的完整可构建源码、许可证和修改说明。第三方组件保留各自的版权及条款。

- 2026-12-29 引入 [whuib/ESP32-PrintBridge 9a22c91](https://github.com/whuib/ESP32-PrintBridge/tree/9a22c913680f107a331efbe26c4af1bf1a18d7ba) 中 GPL-2.0-or-later 的 main/drivers/hp1020/{raster.c,jbig_ar.c,jbig_ar.h}，适配机型限制、作业统计、队列及错误处理。其余改动基于 OnePrintHP 1.0.0 实现。
- [hp1020-macos-driver](https://github.com/UtkarshChandel/hp1020-macos-driver/tree/ab77b01db5ed3e9baf46e353fb8928ab1b518a08) 提供 ZjStream、JBIG 参考实现和测试数据。这里移植到 C 和浏览器 JS，适配 ESP32 分行处理。见 licenses/hp1020-macos-driver.txt。
- [JBIG-KIT](https://www.cl.cam.ac.uk/~mgk25/jbigkit/) 算术编码，Markus Kuhn，保留原始文件头及 GPL 许可。参考样本见 tests/pattern.*。
- [PDF.js 4.10.38](https://github.com/mozilla/pdf.js/tree/v4.10.38) 以 gzip 压缩的独立浏览器脚本提供，保留源文件版权头。Apache-2.0 见 licenses/PDFjs.txt。
- tinf 用于解压驱动数据。版权及许可见 licenses/tinf.txt。
- [qrcode-generator 1.4.4](https://github.com/kazuhikoarase/qrcode-generator) 二维码生成脚本内嵌于固件网页（配网成功页展示含访问码的二维码），保留源文件版权头。MIT 见 licenses/qrcode-generator.txt。
- [ESP-IDF v5.5.3](https://github.com/espressif/esp-idf/tree/v5.5.3) 与 [Espressif mDNS 1.16.1](https://components.espressif.com/components/espressif/mdns/versions/1.16.1) 通过构建系统引入。许可见 licenses 及各上游组件。
- 参考 [SMe12435 的 HP1020 S3 项目](https://github.com/SMe12435/ESP32S3-HP1020-PrintServer)、[OpenPrinting/foo2zjs](https://github.com/OpenPrinting/foo2zjs) 的打印机初始化流程。
- 项目不包含 HP 插件、打印机启动文件、个人配网信息及升级私钥。用户自行获取并遵守对应软件许可。品牌及商标归各自所有，本项目独立维护，未获得打印机厂商或系统打印平台认证。

## OnePrintHP 工作台

工作台、文件与文档处理、打印预览、OTA 校验逻辑、扫码打印协议和 Brother MFC-7470D 编码器取自本地 oneprint-main-integration 0.5.8 工作区并针对 HP 适配。OnePrint 的 MIT 许可见 web/LICENSE-OnePrint。Svelte 与 Lucide 的许可保存在 licenses 目录。
